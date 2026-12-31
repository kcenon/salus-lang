# language: ko
# 위해 행에 연결한 사례: case:idempotent-archive(tests/run/p0-idempotent-archive.sal. salus.workflow의
# 별도 격리, UID+내용 해시 일치 멱등 보관, 해시 불일치 시 기존 객체 보존과 원본 삭제·FHIR 등록 차단을 세 실행기에서 확인).
@HZ-P0-21
기능: 멱등 보관과 원본 식별 보존
  통제: 수신에서 내용이 다르면 따로 격리한다. 본 보관소는 같은 UID에서 내용 해시도 같을 때만 성공으로 보며 내용이 다르면 기존 객체를 보존한다. 다른 객체의 보관은 원본을 지우거나 그 객체로 등록할 근거가 되지 않는다.
  구절 1: 수신에서 내용이 다르면 따로 격리한다
  구절 2: 본 보관소는 같은 UID에서 내용 해시도 같을 때만 성공으로 보며 내용이 다르면 기존 객체를 보존한다
  구절 3: 다른 객체의 보관은 원본을 지우거나 그 객체로 등록할 근거가 되지 않는다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      import salus.workflow;

      fn outcome_tag(o: &workflow::ArchiveWriteOutcome) -> str {
          match *o {
              workflow::ArchiveWriteOutcome::StoredNew => "STORED",
              workflow::ArchiveWriteOutcome::IdempotentMatch => "IDEMPOTENT",
              workflow::ArchiveWriteOutcome::HashMismatchConflict => "CONFLICT",
          }
      }

      fn main() {
          let sel = text::field(io::read_line(), "\n", 0);
          var reg = workflow::archive_registry_new();
          let uid = "1.2.840.999.21.1";
          let s1 = workflow::ingest_to_quarantine(&mut reg, uid, "sha256:orig");
          let o1 = workflow::archive_write_idempotent(&mut reg, s1, uid, "sha256:orig");
          let s2 = workflow::ingest_to_quarantine(&mut reg, uid, "sha256:diff");
          let o_dup = workflow::archive_write_idempotent(&mut reg, s1, uid, "sha256:orig");
          let o_bad = workflow::archive_write_idempotent(&mut reg, s2, uid, "sha256:diff");
          if sel == "separate_quarantine" {
              let distinct = s1 != s2;
              io::println(f"{distinct};{reg.quarantine.len()}");
          } else if sel == "archive_match_vs_conflict" {
              let t1 = outcome_tag(&o1);
              let t2 = outcome_tag(&o_dup);
              let t3 = outcome_tag(&o_bad);
              let kept = workflow::archived_hash_for_uid(&reg, uid);
              io::println(f"{t1};{t2};{t3};{kept}");
          } else {
              let del_ok = workflow::can_delete_quarantine_original(&reg, s1, &o_dup);
              let del_bad = workflow::can_delete_quarantine_original(&reg, s2, &o_bad);
              let reg_ok = workflow::can_register_fhir_for_slot(&reg, s1, &o_dup);
              let reg_bad = workflow::can_register_fhir_for_slot(&reg, s2, &o_bad);
              io::println(f"{del_ok};{del_bad};{reg_ok};{reg_bad}");
          }
      }
      """

  @구절-1
  시나리오: 같은 UID에 다른 내용이 수신되면 별도 격리 슬롯에 보존한다
    조건 표준 입력이 다음과 같다
      """
      separate_quarantine
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      true;2
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-2
  시나리오: 본 보관소는 같은 UID+해시만 성공 처리하고 불일치 시 기존 객체를 보존한다
    조건 표준 입력이 다음과 같다
      """
      archive_match_vs_conflict
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      STORED;IDEMPOTENT;CONFLICT;sha256:orig
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-3
  시나리오: 해시 불일치 객체로는 격리 원본 삭제와 FHIR 등록이 차단된다
    조건 표준 입력이 다음과 같다
      """
      block_delete_and_register
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      true;false;true;false
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다
