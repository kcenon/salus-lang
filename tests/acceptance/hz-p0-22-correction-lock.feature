# language: ko
# 위해 행에 연결한 사례: case:correction-task-lock(tests/run/p0-correction-task-lock.sal. salus.clinical.hazard_models의
# 가능한 반영 상태 누적 보존, 열린 정정 과업 잠금, 반영 기록 삭제·오더 만료 차단을 세 실행기에서 확인).
@HZ-P0-22
기능: 검사 반영 기록 누적과 정정 과업 잠금
  통제: 착수는 가능한 상태를 더하고 기존 상태를 보존한다. 정정 중에는 그 과업의 결정에 따르는 새 착수만 허용한다. 열린 과업의 검사 반영 기록은 지우지 않으며, 묶인 작업이 기다리는 동안 검사 오더의 만료를 적용하지 않는다.
  구절 1: 착수는 가능한 상태를 더하고 기존 상태를 보존한다
  구절 2: 정정 중에는 그 과업의 결정에 따르는 새 착수만 허용한다
  구절 3: 열린 과업의 검사 반영 기록은 지우지 않으며, 묶인 작업이 기다리는 동안 검사 오더의 만료를 적용하지 않는다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      import salus.clinical.hazard_models;

      fn main() {
          let sel = text::field(io::read_line(), "\n", 0);
          var st = hazard_models::correction_state_new("study-22", "ORD-22", 30);
          let _ = hazard_models::initiate_reflection(&mut st, "DEC-1", "PAT-A", "MAY_HAVE_APPLIED");
          let _ = hazard_models::initiate_reflection(&mut st, "DEC-2", "PAT-B", "INITIATED");
          if sel == "additive" {
              let d0 = st.reflections[0].decision_id;
              let s0 = st.reflections[0].status;
              let d1 = st.reflections[1].decision_id;
              io::println(f"{st.reflections.len()};{d0};{s0};{d1}");
          } else if sel == "lock" {
              hazard_models::open_correction_task(&mut st, "TASK-22", "DEC-CORR");
              let blocked = hazard_models::initiate_reflection(&mut st, "DEC-OTHER", "PAT-C", "INITIATED").is_err();
              let allowed = hazard_models::initiate_reflection(&mut st, "DEC-CORR", "PAT-A", "CORRECTION").unwrap_or(0);
              io::println(f"{blocked};{allowed}");
          } else {
              hazard_models::open_correction_task(&mut st, "TASK-22", "DEC-CORR");
              let purge_open = hazard_models::try_purge_reflections(&mut st, 999).is_err();
              let exp_open = hazard_models::try_expire_order(&mut st, 999, 14).is_err();
              hazard_models::close_correction_task(&mut st);
              let exp_closed = hazard_models::try_expire_order(&mut st, 20, 14).unwrap_or(false);
              let purge_closed = hazard_models::try_purge_reflections(&mut st, 40).unwrap_or(0);
              io::println(f"{purge_open};{exp_open};{exp_closed};{purge_closed}");
          }
      }
      """

  @구절-1
  시나리오: 새 착수는 가능한 반영 상태를 추가하고 기존의 반영 가능 기록을 보존한다
    조건 표준 입력이 다음과 같다
      """
      additive
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      2;DEC-1;MAY_HAVE_APPLIED;DEC-2
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-2
  시나리오: 열린 정정 과업 중에는 다른 결정의 착수를 거부하고 과업 결정만 허용한다
    조건 표준 입력이 다음과 같다
      """
      lock
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      true;3
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-3
  시나리오: 열린 과업 동안 반영 기록 삭제와 오더 만료를 차단하고 닫힌 뒤에만 허용한다
    조건 표준 입력이 다음과 같다
      """
      retention_lock
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      true;true;true;2
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다
