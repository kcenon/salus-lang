# language: ko
# 위해 행에 연결한 사례: case:order-version-effects(tests/run/p0-order-version-effects.sal. 착수 시 의존 판
# 일치/불일치, Delivered/Failed/Uncertain 전이 분리, 상충 연결의 정정 과업 보류와 동일 환자·A40 자동 정정 제한 확인).
@HZ-P0-19
기능: 오더 변경과 외부 효과 결과 분리 및 정정 범위 제한
  통제: 착수 때 의존한 판을 확인한다. 성공·실패·불확실을 나눠 기록한다. 이미 반영됐거나 반영됐을 수 있는 상충 연결은 정정 과업에 남긴다. 자동 정정은 환자가 같거나 A40이 같은 사람임을 확정한 경우에 한한다.
  구절 1: 착수 때 의존한 판을 확인한다
  구절 2: 성공·실패·불확실을 나눠 기록한다
  구절 3: 이미 반영됐거나 반영됐을 수 있는 상충 연결은 정정 과업에 남긴다
  구절 4: 자동 정정은 환자가 같거나 A40이 같은 사람임을 확정한 경우에 한한다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      import salus.workflow;

      fn transition_status(from_state: workflow::DeliveryState, to_state: workflow::DeliveryState) -> str {
          match workflow::transition(from_state, to_state) {
              Ok(next) => match next {
                  workflow::DeliveryState::InFlight => "InFlight",
                  workflow::DeliveryState::Delivered => "Delivered",
                  workflow::DeliveryState::Uncertain => "Uncertain",
                  workflow::DeliveryState::Failed => "Failed",
                  _ => "Other",
              },
              Err(_) => "ERR_TRANSITION",
          }
      }

      fn check_start(dep_order: i32, cur_order: i32, dep_pat: i32, cur_pat: i32) -> str {
          if dep_order != cur_order || dep_pat != cur_pat {
              return "STALE_VERSION";
          }
          transition_status(workflow::DeliveryState::Pending, workflow::DeliveryState::InFlight)
      }

      fn conflict_action(state: workflow::DeliveryState, same_pat: bool, a40_ok: bool) -> str {
          match state {
              workflow::DeliveryState::Delivered => {
                  if same_pat || a40_ok { "CORRECTION_AUTO" } else { "CORRECTION_MANUAL_HOLD" }
              },
              workflow::DeliveryState::Uncertain => {
                  if same_pat || a40_ok { "CORRECTION_AUTO" } else { "CORRECTION_MANUAL_HOLD" }
              },
              workflow::DeliveryState::Failed => "REISSUE_ALLOWED",
              _ => "WAIT",
          }
      }

      fn main() {
          let sel = text::field(io::read_line(), "\n", 0);
          if sel == "start_ok" { io::println(check_start(3, 3, 2, 2)); }
          else if sel == "stale_order" { io::println(check_start(2, 3, 2, 2)); }
          else if sel == "stale_pat" { io::println(check_start(3, 3, 1, 2)); }
          else if sel == "out_ok" { io::println(transition_status(workflow::DeliveryState::InFlight, workflow::DeliveryState::Delivered)); }
          else if sel == "out_fail" { io::println(transition_status(workflow::DeliveryState::InFlight, workflow::DeliveryState::Failed)); }
          else if sel == "out_uncertain" { io::println(transition_status(workflow::DeliveryState::InFlight, workflow::DeliveryState::Uncertain)); }
          else if sel == "uncertain_reset" { io::println(transition_status(workflow::DeliveryState::Uncertain, workflow::DeliveryState::Pending)); }
          else if sel == "hold_delivered" { io::println(conflict_action(workflow::DeliveryState::Delivered, false, false)); }
          else if sel == "hold_uncertain" { io::println(conflict_action(workflow::DeliveryState::Uncertain, false, false)); }
          else if sel == "auto_same" { io::println(conflict_action(workflow::DeliveryState::Delivered, true, false)); }
          else { io::println(conflict_action(workflow::DeliveryState::Uncertain, false, true)); }
      }
      """

  @구절-1
  시나리오 개요: 착수 시 의존 판(<입력>)에 따라 허용되거나 오래된 판으로 차단된다(<결과>)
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
      | 입력        | 결과          |
      | start_ok    | InFlight      |
      | stale_order | STALE_VERSION |
      | stale_pat   | STALE_VERSION |

  @구절-2
  시나리오 개요: 외부 효과 결과(<입력>)는 성공·실패·불확실로 나뉘어 전이된다(<결과>)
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
      | 입력            | 결과           |
      | out_ok          | Delivered      |
      | out_fail        | Failed         |
      | out_uncertain   | Uncertain      |
      | uncertain_reset | ERR_TRANSITION |

  @구절-3
  시나리오 개요: 이미 반영됐거나 반영됐을 수 있는 상충 연결(<입력>)은 보류로 남는다(<결과>)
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
      | 입력           | 결과                   |
      | hold_delivered | CORRECTION_MANUAL_HOLD |
      | hold_uncertain | CORRECTION_MANUAL_HOLD |

  @구절-4
  시나리오 개요: 자동 정정은 동일 환자이거나 A40이 확정한 경우(<입력>)에만 허용된다(<결과>)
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
      | 입력      | 결과            |
      | auto_same | CORRECTION_AUTO |
      | auto_a40  | CORRECTION_AUTO |
