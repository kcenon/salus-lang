# language: ko
# 위해 행에 연결한 사례: case:journal-restart(tests/run/p0-journal-restart.sal. salus.clinical.hazard_models의
# 승인 인스턴스·후속 작업 내구 연결과 보관·FHIR 커밋 경계 중단 뒤 재시작 복구를 세 실행기에서 확인).
@HZ-P0-18
기능: 보관 저널과 커밋 경계 재시작 복구
  통제: 승인한 인스턴스와 후속 작업을 내구성 있는 상태에 연결하고, 커밋 단계 사이에서 재시작해 복구한다.
  구절 1: 승인한 인스턴스와 후속 작업을 내구성 있는 상태에 연결하고
  구절 2: 커밋 단계 사이에서 재시작해 복구한다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      import salus.clinical.hazard_models;

      fn main() {
          let sel = text::field(io::read_line(), "\n", 0);
          var j = hazard_models::journal_new();
          let _ = hazard_models::journal_accept_instance(&mut j, "sop-1", "study-1");
          if sel == "link_state" {
              let ph = j.records[0].phase;
              let linked = j.records[0].registration_job_linked;
              let q = j.records[0].quarantine_intact;
              io::println(f"{ph};{linked};{q}");
          } else {
              let s1 = hazard_models::journal_commit_archive(&mut j, "sop-1", true);
              let r1 = hazard_models::journal_restart_recover(&mut j, "sop-1");
              let _ = hazard_models::journal_accept_instance(&mut j, "sop-2", "study-2");
              let _ = hazard_models::journal_commit_archive(&mut j, "sop-2", false);
              let s2 = hazard_models::journal_send_fhir(&mut j, "sop-2", true);
              let r2 = hazard_models::journal_restart_recover(&mut j, "sop-2");
              io::println(f"{s1};{r1};{j.records[0].fhir_writes};{s2};{r2};{j.records[1].fhir_writes}");
          }
      }
      """

  @구절-1
  시나리오: 승인된 인스턴스는 격리 원본과 후속 등록 작업에 내구성 있는 상태로 연결된다
    조건 표준 입력이 다음과 같다
      """
      link_state
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      RECEIVED;true;true
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-2
  시나리오: 보관 완료 직후 및 FHIR 쓰기 직후 중단해도 재시작 복구가 중복 없이 완료한다
    조건 표준 입력이 다음과 같다
      """
      restart_boundaries
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      STOPPED_AFTER_ARCHIVE;RECOVERED_REGISTERED_DONE;1;STOPPED_AFTER_FHIR_BEFORE_COMMIT;RECONCILED_DONE_NO_DUP;1
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다
