# language: ko
# 위해 행에 연결한 사례: case:optional-chain(tests/run/p0-optional-chain.sal. `packet?.payload.values[index(allowed)]`에서 None이면
# 첨자 인자의 단언이 실행되지 않고, Some이면 읽은 값이 Some(7)이라는 단언을 AST에서 확인).
# 이 파일이 그 사례 밖에서 더 보는 것: 건너뛰는 후위 연산을 첨자와 메서드 호출 인자로, None이 나오는 자리를 바깥 값과 안쪽 필드로
# 넓히고, 건너뛴 인자가 범위 밖 첨자여도 패닉이 나지 않는다는 것(평가했다면 멈춘다), Some에서는 같은 체인이 첨자에 맞는 원소를
# 읽고 인자를 한 번만 평가한다는 것, Some에서 범위 밖 첨자는 그 첨자 위치에서 멈춘다는 짝(Some도 건너뛰는 결함을 가른다)을 세
# 실행기와 감사 줄로 본다.
@HZ-P0-13
기능: 옵셔널 체인의 None 건너뛰기와 Some 읽기
  통제: `None`에서는 이어지는 후위 연산 전체를 건너뛴다. `Some`에서는 같은 경로에서 실제 값을 읽는다.
  구절 1: None에서는 이어지는 후위 연산 전체를 건너뛴다
  구절 2: Some에서는 같은 경로에서 실제 값을 읽는다

  @구절-1
  시나리오 개요: <None 자리>가 None이면 체인 뒤의 <후위 연산>과 그 인자를 평가하지 않고 None이 된다
    조건 다음 Salus 소스가 있다
      """
      module t;
      struct Payload {
          values: [i32; 2];
          fn pick(self, at: i32) -> i32 { self.values[at] }
      }
      struct Packet { payload: Payload?; }
      fn arg(at: i32) -> i32 {
          trace::audit(f"arg {at}");
          at
      }
      fn packet(kind: i32) -> Packet? {
          if kind == 0 { return None; }
          if kind == 1 { return Some(Packet { payload: None }); }
          Some(Packet { payload: Some(Payload { values: [7, 9] }) })
      }
      fn main() {
          io::println("before");
          io::println(<식> ?? -1);
          io::println("after");
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      before
      -1
      after
      """
    그리고 감사 줄이 없다
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | None 자리   | 후위 연산        | 식                                   |
      | 바깥 패킷   | 첨자             | packet(0)?.payload?.values[arg(5)]   |
      | 바깥 패킷   | 메서드 호출 인자 | packet(0)?.payload?.pick(arg(5))     |
      | 안쪽 페이로드 | 첨자           | packet(1)?.payload?.values[arg(5)]   |
      | 안쪽 페이로드 | 메서드 호출 인자 | packet(1)?.payload?.pick(arg(5))   |

  @구절-2
  시나리오 개요: 값이 모두 있으면 같은 체인(<후위 연산>)이 첨자 <첨자>의 원소 <값>을 읽고 인자를 한 번 평가한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      struct Payload {
          values: [i32; 2];
          fn pick(self, at: i32) -> i32 { self.values[at] }
      }
      struct Packet { payload: Payload?; }
      fn arg(at: i32) -> i32 {
          trace::audit(f"arg {at}");
          at
      }
      fn packet(kind: i32) -> Packet? {
          if kind == 0 { return None; }
          if kind == 1 { return Some(Packet { payload: None }); }
          Some(Packet { payload: Some(Payload { values: [7, 9] }) })
      }
      fn main() {
          io::println("before");
          io::println(<식> ?? -1);
          io::println("after");
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      before
      <값>
      after
      """
    그리고 감사 줄은 차례대로 다음과 같다
      | arg <첨자> |
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 후위 연산        | 식                                 | 첨자 | 값 |
      | 첨자             | packet(2)?.payload?.values[arg(0)] | 0    | 7  |
      | 첨자             | packet(2)?.payload?.values[arg(1)] | 1    | 9  |
      | 메서드 호출 인자 | packet(2)?.payload?.pick(arg(1))   | 1    | 9  |

  @구절-2
  시나리오: 값이 모두 있으면 범위 밖 첨자를 실제로 평가해 그 첨자 위치에서 멈춘다
    조건 다음 Salus 소스가 있다
      """
      module t;
      struct Payload { values: [i32; 2]; }
      struct Packet { payload: Payload?; }
      fn arg(at: i32) -> i32 {
          trace::audit(f"arg {at}");
          at
      }
      fn packet(kind: i32) -> Packet? {
          if kind == 0 { return None; }
          if kind == 1 { return Some(Packet { payload: None }); }
          Some(Packet { payload: Some(Payload { values: [7, 9] }) })
      }
      fn main() {
          io::println("before");
          io::println(packet(2)?.payload?.values[arg(5)] ?? -1);
          io::println("after");
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 0이다
    그리고 진단이 없다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 다음과 같다
      """
      before
      """
    그리고 감사 줄은 차례대로 다음과 같다
      | arg 5 |
    그리고 진단은 15행 43열의 E_RUNTIME이다
    그리고 진단 설명에 "out of bounds" 문자열이 있다
    그리고 세 실행기의 결과가 같다
