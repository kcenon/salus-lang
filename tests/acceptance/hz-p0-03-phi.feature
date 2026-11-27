# language: ko
# 위해 행에 연결한 사례: case:phi(log::info 안의 f-문자열 보간 하나를 check·AST run이 E_PHI로 거부하고 출력에 합성 식별자가
# 없다), case:phi-fixed(보호 값을 뺀 소스의 AST 출력), CL-04의 주장 사례.
# 이 파일이 그 사례 밖에서 더 보는 것: "로그로 흐르는 식"을 값 직접 전달, 다른 이름·구조체 필드·함수 반환을 거친 보간, 문자열
# 덧셈으로 넓히고, 합성 식별자의 노출 검사를 MIR·네이티브(빌드 출력 포함)와 실행 중 패닉의 오류 출력까지 넓힌다.
# tests/g2/test_engines.py와 tests/prototype/test_cli.py에도 E_PHI 시험이 많지만 이 위해 행에는 연결되어 있지 않다.
@HZ-P0-03
기능: 보호 값이 로그와 출력으로 흐르는 식의 거부
  통제: 보호 값이 로그로 흐르는 식을 거부한다. 오류와 수정 후 출력에서 합성 식별자의 노출도 검사한다.
  구절 1: 보호 값이 로그로 흐르는 식을 거부한다
  구절 2: 오류 출력에서 합성 식별자의 노출을 검사한다
  구절 3: 수정 후 출력에서 합성 식별자의 노출을 검사한다

  @구절-1 @구절-2
  시나리오 개요: 보호 값이 <경로> 경로로 로그 호출에 닿으면 E_PHI로 거부하고 어느 출력에도 식별자가 없다
    조건 다음 Salus 소스가 있다
      """
      module t;
      struct Record { id: Phi<str>; }
      fn pass(value: Phi<str>) -> Phi<str> { value }
      fn main() {
          let id = Phi::new("SYNTHETIC-ID");
          <문장>
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 6행 <열>열의 E_PHI이다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 진단은 6행 <열>열의 E_PHI이다
    그리고 어느 출력에도 "SYNTHETIC-ID" 문자열이 없다

    예:
      | 경로             | 문장                                                     | 열 |
      | 보간             | log::info(f"patient {id}");                              | 26 |
      | 값 직접          | log::info(id);                                           | 15 |
      | 다른 이름        | let copy = id; log::info(f"{copy}");                     | 33 |
      | 구조체 필드      | let r = Record { id: id }; log::info(f"{r.id}");         | 47 |
      | 함수 반환        | log::info(f"{pass(id)}");                                | 18 |
      | 문자열 덧셈      | let line = "patient " + id; log::info(line);             | 27 |

  @구절-2
  시나리오: 보호 값이 살아 있는 동안 실행 중 패닉이 나도 오류 출력에 식별자가 없다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let id = Phi::new("SYNTHETIC-ID");
          let values = [1, 2];
          let index: i32 = 2;
          io::println(values[index]);
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 진단은 6행 23열의 E_RUNTIME이다
    그리고 어느 출력에도 "SYNTHETIC-ID" 문자열이 없다

  @구절-3
  시나리오: 보호 값을 메시지에서 뺀 수정본은 세 실행기에서 같은 출력을 내고 식별자를 내지 않는다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let id = Phi::new("SYNTHETIC-ID");
          log::info("accepted");
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 0이다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      accepted
      """
    그리고 세 실행기의 결과가 같다
    그리고 어느 출력에도 "SYNTHETIC-ID" 문자열이 없다
