# language: ko
# 위해 행에 연결한 사례: case:drop-normal·case:unwind-assert(한 함수 안의 가드 둘이 정상 종료와 단언 실패에서 inner, outer
# 순서로 해제), case:panic-cleanup(피호출 함수의 단언 실패 뒤 호출자의 after가 돌지 않고 worker, caller 순서로 해제).
# 이 파일이 그 사례 밖에서 더 보는 것: 블록·반복·구조체 필드로 겹친 가드의 순서, 옮긴 가드가 받은 쪽에서 한 번만 해제되고 원래
# 자리에서 다시 해제되지 않는다는 "한 번씩", 두 단계 아래의 패닉에서 중간 함수와 호출자의 다음 문장이 모두 건너뛰어지는 것.
# tests/g2/test_engines.py가 대입·옮김·필드의 해제 순서를 세 실행기에서 넓게 대조하지만 이 위해 행에는 연결되어 있지 않다.
@HZ-P0-06
기능: 패닉과 소멸에서 가드의 해제
  통제: 중첩된 가드를 역순으로 한 번씩 해제한다. 피호출 함수 패닉 뒤에는 호출자의 다음 문장을 건너뛴다.
  구절 1: 중첩된 가드를 역순으로 해제한다
  구절 2: 가드를 한 번씩 해제한다
  구절 3: 피호출 함수 패닉 뒤에는 호출자의 다음 문장을 건너뛴다

  배경:
    조건 다음 Salus 소스가 있다
      """
      module t;
      struct Guard {
          label: str;
          ~Guard() { trace::audit(self.label); }
      }
      struct Holder {
          inner: Guard;
          ~Holder() { trace::audit("holder"); }
      }
      fn consume(g: Guard) {
          io::println("consume");
      }
      fn fail() {
          let deep = Guard { label: "deep" };
          assert(false);
          io::println("fail-after");
      }
      fn middle() {
          let outer = Guard { label: "middle-outer" };
          let inner = Guard { label: "middle-inner" };
          fail();
          io::println("middle-after");
      }
      fn nested() {
          let holder = Holder { inner: Guard { label: "field" } };
          {
              let block = Guard { label: "block" };
              io::println("in-block");
          }
          var i: i32 = 0;
          while i < 2 {
              let step = Guard { label: f"loop {i}" };
              i += 1;
          }
          let last = Guard { label: "last" };
          io::println("nested-end");
      }
      fn moved() {
          let kept = Guard { label: "kept" };
          let given = Guard { label: "given" };
          consume(given);
          io::println("moved-end");
      }
      fn main() {
          let input = text::field(io::read_line(), "\n", 0);
          let caller = Guard { label: "caller" };
          if input == "nested" { nested(); }
          if input == "moved" { moved(); }
          if input == "panic" {
              middle();
              io::println("caller-after");
          }
          io::println("main-end");
      }
      """

  @구절-1
  시나리오: 블록·반복·구조체 필드로 겹친 가드를 정상 종료에서 만든 순서의 역순으로 해제한다
    조건 표준 입력이 다음과 같다
      """
      nested
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      in-block
      nested-end
      main-end
      """
    그리고 감사 줄은 차례대로 다음과 같다
      | block  |
      | loop 0 |
      | loop 1 |
      | last   |
      | holder |
      | field  |
      | caller |
    그리고 세 실행기의 결과가 같다

  @구절-2
  시나리오: 옮긴 가드는 받은 함수가 끝날 때 한 번만 해제하고 원래 자리에서 다시 해제하지 않는다
    조건 표준 입력이 다음과 같다
      """
      moved
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      consume
      moved-end
      main-end
      """
    그리고 감사 줄은 차례대로 다음과 같다
      | given  |
      | kept   |
      | caller |
    그리고 세 실행기의 결과가 같다

  @구절-1 @구절-2 @구절-3
  시나리오: 두 단계 아래의 패닉은 각 함수의 다음 문장을 건너뛰고 모든 가드를 안쪽부터 한 번씩 해제한다
    조건 표준 입력이 다음과 같다
      """
      panic
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 감사 줄은 차례대로 다음과 같다
      | deep         |
      | middle-inner |
      | middle-outer |
      | caller       |
    그리고 진단은 15행 5열의 E_RUNTIME이다
    그리고 세 실행기의 결과가 같다
