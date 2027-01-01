# language: ko
# 위해 행에 연결한 사례: case:archive-coercion(tests/run/p0-archive-coercion.sal. salus.clinical.hazard_models의
# 본 보관소 첫 쓰기 속성 강제·Original Attributes Sequence 기록, 강제 후 해시 비교, 정책 미정 검토 내보내기·재강제 차단을 세 실행기에서 확인).
@HZ-P0-23
기능: 본 보관소 첫 쓰기 속성 강제와 해시 비교
  통제: 본 보관소에 처음 쓸 때 속성을 결정에 맞추고 원래 값은 Original Attributes Sequence에 남긴다. 강제 뒤의 해시를 비교한다. 방법이 정해지지 않았으면 검토용 내보내기로 보내고 이미 보관한 영상은 다시 강제하지 않는다.
  구절 1: 본 보관소에 처음 쓸 때 속성을 결정에 맞추고 원래 값은 Original Attributes Sequence에 남긴다
  구절 2: 강제 뒤의 해시를 비교한다
  구절 3: 방법이 정해지지 않았으면 검토용 내보내기로 보내고 이미 보관한 영상은 다시 강제하지 않는다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      import salus.clinical.hazard_models;

      fn main() {
          let sel = text::field(io::read_line(), "\n", 0);
          var arch = hazard_models::coercion_archive_new();
          if sel == "first_coerce" {
              let r = hazard_models::archive_coerce_first_write(
                  &mut arch, "sop-1", "PAT-HDR", "ORD-HDR", "px1", "PAT-DEC", "ORD-DEC", true
              );
              let has_seq = arch.stored[0].has_orig_attr_seq;
              io::println(f"{r.status};{r.stored_patient_id};{r.orig_patient_id};{has_seq}");
          } else if sel == "post_hash" {
              let _ = hazard_models::archive_coerce_first_write(
                  &mut arch, "sop-1", "PAT-HDR", "ORD-HDR", "px1", "PAT-DEC", "ORD-DEC", true
              );
              let same = hazard_models::archive_coerce_first_write(
                  &mut arch, "sop-1", "PAT-HDR", "ORD-HDR", "px1", "PAT-DEC", "ORD-DEC", true
              );
              let diff = hazard_models::archive_coerce_first_write(
                  &mut arch, "sop-1", "PAT-HDR", "ORD-HDR", "px2", "PAT-DEC", "ORD-DEC", true
              );
              io::println(f"{same.status};{diff.status}");
          } else {
              let undef = hazard_models::archive_coerce_first_write(
                  &mut arch, "sop-undef", "PAT-HDR", "ORD-HDR", "px1", "PAT-DEC", "ORD-DEC", false
              );
              let _ = hazard_models::archive_coerce_first_write(
                  &mut arch, "sop-1", "PAT-HDR", "ORD-HDR", "px1", "PAT-DEC", "ORD-DEC", true
              );
              let recoerce = hazard_models::archive_coerce_first_write(
                  &mut arch, "sop-1", "PAT-HDR", "ORD-HDR", "px1", "PAT-OTHER", "ORD-OTHER", true
              );
              io::println(f"{undef.status};{arch.review_exports.len()};{recoerce.status};{recoerce.stored_patient_id}");
          }
      }
      """

  @구절-1
  시나리오: 본 보관소 첫 쓰기에서 속성을 결정에 맞추고 원래 값을 Original Attributes Sequence에 남긴다
    조건 표준 입력이 다음과 같다
      """
      first_coerce
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      COERCED_AND_ARCHIVED;PAT-DEC;PAT-HDR;true
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-2
  시나리오: 강제 뒤의 내용 해시가 일치할 때만 멱등 성공이고 불일치 시 기존 객체를 보존한다
    조건 표준 입력이 다음과 같다
      """
      post_hash
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      IDEMPOTENT_POST_COERCION_MATCH;HASH_CONFLICT_PRESERVED
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다

  @구절-3
  시나리오: 강제 정책이 미정이면 검토용 내보내기로 보내고 이미 보관한 영상은 재강제하지 않는다
    조건 표준 입력이 다음과 같다
      """
      undef_and_no_recoerce
      """
    만일 네 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      REVIEW_EXPORT_UNDEFINED_POLICY;1;NO_RECOERCE_ALREADY_ARCHIVED;PAT-DEC
      """
    그리고 진단이 없다
    그리고 네 실행기의 결과가 같다
