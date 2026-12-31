# language: ko
# 위해 행에 연결한 사례: case:net-bounded-timeouts(tests/run/p0-net-bounded-timeouts.sal. salus.clinical.net_deadline의
# 연결·쓰기·수신 도중 읽기(슬로우 드립)·유휴 연결 기한과 상한(1..300000ms) 검증을 세 실행기에서 확인.
# 실제 소켓·TLS 단조 기한은 tests/prototype/test_rt_tls_http_abi.py와 test_c99_vs_kcenon_parity.py에서 함께 확인).
@HZ-P0-16
기능: 네트워크 연결·쓰기·수신 도중 읽기·유휴 연결 기한과 상한
  통제: 연결·쓰기·수신 도중 읽기·유휴 연결 각각에 대해 기한과 상한을 검증한다.
  구절 1: 연결 기한과 상한을 검증한다
  구절 2: 쓰기 기한과 상한을 검증한다
  구절 3: 수신 도중 읽기 기한과 상한을 검증한다
  구절 4: 유휴 연결 기한과 상한을 검증한다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      import salus.clinical.net_deadline;

      fn main() {
          let sel = text::field(io::read_line(), "\n", 0);
          if sel == "connect" {
              let bad_lo = net_deadline::validate_policy(0, 1000, 1000, 1000).is_err();
              let bad_hi = net_deadline::validate_policy(300001, 1000, 1000, 1000).is_err();
              let ok = net_deadline::outcome_label(net_deadline::check_phase_deadline("connect", 100, 500, true));
              let to = net_deadline::outcome_label(net_deadline::check_phase_deadline("connect", 500, 500, false));
              io::println(f"{bad_lo};{bad_hi};{ok};{to}");
          } else if sel == "write" {
              let bad_lo = net_deadline::validate_policy(1000, 0, 1000, 1000).is_err();
              let bad_hi = net_deadline::validate_policy(1000, 300001, 1000, 1000).is_err();
              let ok = net_deadline::outcome_label(net_deadline::check_phase_deadline("write", 250, 1000, true));
              let to = net_deadline::outcome_label(net_deadline::check_phase_deadline("write", 1001, 1000, true));
              io::println(f"{bad_lo};{bad_hi};{ok};{to}");
          } else if sel == "partial_read" {
              let bad_lo = net_deadline::validate_policy(1000, 1000, 0, 1000).is_err();
              let bad_hi = net_deadline::validate_policy(1000, 1000, 300001, 1000).is_err();
              var drip: Vec<i32> = Vec::<i32>::new();
              drip.push(80);
              drip.push(80);
              drip.push(80);
              let to = net_deadline::outcome_label(net_deadline::check_mid_message_read(&drip, false, 200));
              var fast: Vec<i32> = Vec::<i32>::new();
              fast.push(40);
              fast.push(60);
              let ok = net_deadline::outcome_label(net_deadline::check_mid_message_read(&fast, true, 200));
              io::println(f"{bad_lo};{bad_hi};{ok};{to}");
          } else {
              let bad_lo = net_deadline::validate_policy(1000, 1000, 1000, 0).is_err();
              let bad_hi = net_deadline::validate_policy(1000, 1000, 1000, 300001).is_err();
              let ok = net_deadline::outcome_label(net_deadline::check_idle_connection(500, true, 5000));
              let to = net_deadline::outcome_label(net_deadline::check_idle_connection(5000, false, 5000));
              io::println(f"{bad_lo};{bad_hi};{ok};{to}");
          }
      }
      """

  @구절-1
  시나리오: 연결 기한 상한 위반은 거부되고 기한 초과는 연결 시간 초과로 끝난다
    조건 표준 입력이 다음과 같다
      """
      connect
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      true;true;COMPLETED;TIMEOUT:connect
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-2
  시나리오: 쓰기 기한 상한 위반은 거부되고 기한 초과는 쓰기 시간 초과로 끝난다
    조건 표준 입력이 다음과 같다
      """
      write
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      true;true;COMPLETED;TIMEOUT:write
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-3
  시나리오: 메시지 일부만 천천히 보내는 연결은 전체 단조 기한에서 시간 초과로 끊긴다
    조건 표준 입력이 다음과 같다
      """
      partial_read
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      true;true;COMPLETED;TIMEOUT:partial_read
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-4
  시나리오: 유휴 연결 상한 위반은 거부되고 유휴 기한 도달 시 시간 초과로 끝난다
    조건 표준 입력이 다음과 같다
      """
      idle
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      true;true;COMPLETED;TIMEOUT:idle
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다
