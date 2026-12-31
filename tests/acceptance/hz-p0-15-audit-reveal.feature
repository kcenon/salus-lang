# language: ko
# 위해 행에 연결한 사례: case:audit-fail-closed(tests/run/p0-audit-fail-closed.sal. salus.clinical.hazard_models의
# 감사 장애 시 일반 열람·환자 연결 차단, 영상 격리·보류 감사·경보 보존, 제품 설정 기반 응급 경로 통제를 세 실행기에서 확인).
@HZ-P0-15
기능: 감사 장애 시 열람·환자 연결 차단과 격리·응급 통제
  통제: 일반 열람과 환자 연결 변경을 차단한다. 이때 영상은 격리에 보존하고 보류 감사와 경보를 남긴다. 응급 경로는 제품이 켠 경우에 한해 별도의 역할·사유·보류 감사·시간 제한을 적용한다.
  구절 1: 일반 열람과 환자 연결 변경을 차단한다
  구절 2: 이때 영상은 격리에 보존하고 보류 감사와 경보를 남긴다
  구절 3: 응급 경로는 제품이 켠 경우에 한해 별도의 역할·사유·보류 감사·시간 제한을 적용한다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      import salus.clinical.hazard_models;

      fn main() {
          let sel = text::field(io::read_line(), "\n", 0);
          var st = hazard_models::audit_gate_new(false);
          if sel == "block_normal" {
              let r1 = hazard_models::gate_normal_reveal(&mut st, "ops1", "S1", Phi::new("SYN-15"), 1000);
              let r2 = hazard_models::gate_normal_patient_link(&mut st, "ops1", "S1", "MRN-2", 1100);
              io::println(f"{r1.allowed};{r1.code};{r2.allowed};{r2.code}");
          } else if sel == "quarantine_preserve" {
              let r = hazard_models::gate_receive_study(&mut st, "S1", 1200);
              io::println(f"{r.code};{st.quarantined_studies.len()};{st.pending_audits.len()};{st.alerts.alerts.len()}");
          } else {
              let pol_off = hazard_models::AuditGatePolicy { emergency_enabled: false, max_emergency_ttl_ms: 60000 };
              let pol_on = hazard_models::AuditGatePolicy { emergency_enabled: true, max_emergency_ttl_ms: 60000 };
              let a = hazard_models::gate_emergency_action(&mut st, &pol_off, "er1", "emergency_clinician", "S1", "trauma", 30000, 1300);
              let b = hazard_models::gate_emergency_action(&mut st, &pol_on, "ops1", "radiology_ops", "S1", "trauma", 30000, 1300);
              let c = hazard_models::gate_emergency_action(&mut st, &pol_on, "er1", "emergency_clinician", "S1", " ", 30000, 1300);
              let d = hazard_models::gate_emergency_action(&mut st, &pol_on, "er1", "emergency_clinician", "S1", "trauma", 90000, 1300);
              let e = hazard_models::gate_emergency_action(&mut st, &pol_on, "er1", "emergency_clinician", "S1", "trauma", 30000, 1300);
              io::println(f"{a.code};{b.code};{c.code};{d.code};{e.code};{e.expires_ms};{st.pending_audits.len()}");
          }
      }
      """

  @구절-1
  시나리오: 감사 장애 시 일반 열람과 환자 연결 변경이 모두 차단된다
    조건 표준 입력이 다음과 같다
      """
      block_normal
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      false;E_AUDIT_BLOCKED;false;E_AUDIT_BLOCKED
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-2
  시나리오: 감사 장애 중 수신 영상은 격리에 보존되고 보류 감사와 경보가 남는다
    조건 표준 입력이 다음과 같다
      """
      quarantine_preserve
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      QUARANTINED_PENDING_AUDIT;1;1;1
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-3
  시나리오: 응급 경로는 제품 활성화·별도 역할·사유·시간 제한을 만족할 때만 보류 감사와 함께 허용된다
    조건 표준 입력이 다음과 같다
      """
      emergency_controls
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      E_EMERGENCY_DISABLED;E_EMERGENCY_ROLE;E_EMERGENCY_REASON;E_EMERGENCY_TTL;EMERGENCY_ALLOWED;31300;1
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다
