# language: ko
# 위해 행에 연결한 사례: case:match-gap·case:enum-gap·case:string-pattern-gap(예제의 마지막 분기를 지운 사본을 check·AST
# run이 match 키워드 위치의 E_MATCH와 빠진 값 5·Job::Held·other strings로 거부), case:match-queue(완전한 i32 분기의 AST 출력),
# CL-19의 주장 사례.
# 이 파일이 그 사례 밖에서 더 보는 것: 세 종류(i32 구간, 열거형 변형, 문자열)마다 빠진 값을 채운 짝이 받히고 새 분기에
# 닿는다는 것, 가드가 있는 분기와 가드가 있는 `_`는 그 값을 처리한 것으로 세지 않는다는 것(가드 없는 분기를 더한 짝은 가드의
# 참·거짓에 따라 두 분기로 갈린다), 가드 없는 `_`와 이름 바인딩은 기본 분기로 센다는 것, 세 실행기도 check와 같은 위치에서
# 실행 전에 거부한다는 것, 완전한 분기의 처음 맞는 분기 선택(구간 끝, 가드가 거짓일 때의 다음 분기, 대소문자)을 세 실행기에서
# 대조하는 것이다. tests/g2/test_engines.py에도 match 실행 대조가 있으나 이 위해 행에는 연결되어 있지 않다.
@HZ-P0-05
기능: match의 미처리 값 진단과 완전한 분기의 실행
  통제: 가드와 기본 분기를 고려해 미처리 값을 진단한다. 완전한 분기의 실행 결과도 대조한다.
  구절 1: 미처리 값을 진단한다
  구절 2: 가드를 고려해 미처리 값을 진단한다
  구절 3: 기본 분기를 고려해 미처리 값을 진단한다
  구절 4: 완전한 분기의 실행 결과도 대조한다

  @구절-1
  시나리오 개요: 빠진 <종류>가 있는 match는 실행 전에 E_MATCH로 거부하고 빠진 값(<빠진 값>)을 알린다
    조건 다음 Salus 소스가 있다
      """
      module t;
      enum Order { Pending, Held(i32), Done }
      fn classify(value: <타입>, paused: bool) -> str {
          match value {
              <분기>
          }
      }
      fn main() {
          io::println("before");
          io::println(classify(<값>, false));
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 4행 5열의 E_MATCH이다
    그리고 진단 설명에 "missing <빠진 값>;" 문자열이 있다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 진단은 4행 5열의 E_MATCH이다
    그리고 세 실행기의 결과가 같다

    예:
      | 종류        | 타입  | 분기                                                                                  | 값            | 빠진 값       |
      | i32 구간    | i32   | -2147483648..0 => "invalid", 0 => "empty", 1..=4 => "ready", 6..=2147483647 => "backlog", | 3             | 5             |
      | 열거형 변형 | Order | Order::Pending => "pending", Order::Held(_) => "held",                                | Order::Pending | Order::Done   |
      | 문자열      | str   | "ACK" => "accepted", "NAK" => "refused",                                              | "ACK"         | other strings |

  @구절-1
  시나리오 개요: 빠진 <종류>를 가드 없는 분기로 채우면 받아 그 값을 새 분기로 분류한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      enum Order { Pending, Held(i32), Done }
      fn classify(value: <타입>, paused: bool) -> str {
          match value {
              <분기>
          }
      }
      fn main() {
          io::println(classify(<값>, false));
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <결과>
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 종류        | 타입  | 분기                                                                                                  | 값          | 결과  |
      | i32 구간    | i32   | -2147483648..0 => "invalid", 0 => "empty", 1..=4 => "ready", 5 => "five", 6..=2147483647 => "backlog", | 5           | five  |
      | 열거형 변형 | Order | Order::Pending => "pending", Order::Held(_) => "held", Order::Done => "done",                         | Order::Done | done  |
      | 문자열      | str   | "ACK" => "accepted", "NAK" => "refused", _ => "other",                                                | "ack"       | other |

  @구절-2
  시나리오 개요: <종류>의 빠진 값(<빠진 값>)을 가드가 있는 분기로만 받으면 처리하지 않은 것으로 보고 E_MATCH로 거부한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      enum Order { Pending, Held(i32), Done }
      fn classify(value: <타입>, paused: bool) -> str {
          match value {
              <분기>
          }
      }
      fn main() {
          io::println(classify(<값>, true));
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 4행 5열의 E_MATCH이다
    그리고 진단 설명에 "missing <빠진 값>;" 문자열이 있다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 진단은 4행 5열의 E_MATCH이다
    그리고 세 실행기의 결과가 같다

    예:
      | 종류        | 타입  | 분기                                                                                                         | 값          | 빠진 값     |
      | i32 구간    | i32   | -2147483648..0 => "invalid", 0 => "empty", 1..=4 => "ready", 5 if paused => "paused", 6..=2147483647 => "backlog", | 5           | 5           |
      | 열거형 변형 | Order | Order::Pending => "pending", Order::Held(_) => "held", Order::Done if paused => "paused",                    | Order::Done | Order::Done |
      | 열거형 페이로드 | Order | Order::Pending => "pending", Order::Held(n) if n > 0 => "held", Order::Done => "done",                   | Order::Done | Order::Held |

  @구절-2
  시나리오 개요: 가드가 있는 분기 뒤에 같은 <종류> 값을 가드 없이 받으면 받히고, 가드가 참이면 앞 분기, 거짓이면 뒤 분기로 간다
    조건 다음 Salus 소스가 있다
      """
      module t;
      enum Order { Pending, Held(i32), Done }
      fn classify(value: <타입>, paused: bool) -> str {
          match value {
              <분기>
          }
      }
      fn main() {
          io::println(classify(<값>, true));
          io::println(classify(<값>, false));
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      paused
      <거짓일 때>
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 종류        | 타입  | 분기                                                                                                                         | 값          | 거짓일 때 |
      | i32 구간    | i32   | -2147483648..0 => "invalid", 0 => "empty", 1..=4 => "ready", 5 if paused => "paused", 5 => "five", 6..=2147483647 => "backlog", | 5           | five      |
      | 열거형 변형 | Order | Order::Pending => "pending", Order::Held(_) => "held", Order::Done if paused => "paused", Order::Done => "done",              | Order::Done | done      |
      | 문자열      | str   | "ACK" => "accepted", "BUSY" if paused => "paused", "BUSY" => "retry", _ => "other",                                          | "BUSY"      | retry     |

  @구절-3
  시나리오 개요: 가드 없는 기본 분기(<기본 분기>)는 앞 분기가 받지 않은 <종류> 값을 모두 받아 진단하지 않는다
    조건 다음 Salus 소스가 있다
      """
      module t;
      enum Order { Pending, Held(i32), Done }
      fn classify(value: <타입>, paused: bool) -> str {
          match value {
              <분기>
              <기본 분기> => "other",
          }
      }
      fn main() {
          io::println(classify(<값>, false));
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 0이다
    그리고 진단이 없다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      other
      """
    그리고 세 실행기의 결과가 같다

    예:
      | 종류        | 타입  | 분기                                    | 기본 분기 | 값          |
      | i32 구간    | i32   | 0 => "empty", 1..=4 => "ready",         | _         | 2147483647  |
      | i32 구간    | i32   | 0 => "empty", 1..=4 => "ready",         | rest      | -2147483648 |
      | 열거형 변형 | Order | Order::Pending => "pending",            | _         | Order::Done |
      | 문자열      | str   | "ACK" => "accepted",                    | _         | ""          |

  @구절-2 @구절-3
  시나리오 개요: 가드가 있는 `_`는 기본 분기로 세지 않아 <종류>의 남은 값(<빠진 값>)을 E_MATCH로 알린다
    조건 다음 Salus 소스가 있다
      """
      module t;
      enum Order { Pending, Held(i32), Done }
      fn classify(value: <타입>, paused: bool) -> str {
          match value {
              <분기>
              _ if paused => "other",
          }
      }
      fn main() {
          io::println(classify(<값>, true));
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 4행 5열의 E_MATCH이다
    그리고 진단 설명에 "missing <빠진 값>;" 문자열이 있다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 진단은 4행 5열의 E_MATCH이다
    그리고 세 실행기의 결과가 같다

    예:
      | 종류        | 타입  | 분기                                         | 값          | 빠진 값       |
      | i32 구간    | i32   | -2147483648..0 => "invalid", 0 => "empty",   | 1           | 1             |
      | 열거형 변형 | Order | Order::Pending => "pending", Order::Held(_) => "held", | Order::Done | Order::Done   |
      | 문자열      | str   | "ACK" => "accepted",                         | "ack"       | other strings |

  @구절-4
  시나리오: 완전한 분기는 위에서부터 처음 맞는 분기를 고르고, 가드가 거짓이면 다음 분기로 가며, 세 실행기가 같은 결과를 낸다
    조건 다음 Salus 소스가 있다
      """
      module t;
      enum Order { Pending, Held(i32), Done }
      fn queue(count: i32, paused: bool) -> str {
          match count {
              -2147483648..0 => "invalid",
              0 => "empty",
              1..=8 if paused => "paused",
              1..=4 | 8 => "ready",
              _ => "waiting",
          }
      }
      fn order(value: Order, urgent: bool) -> str {
          match value {
              Order::Held(n) if n < 0 => "invalid",
              Order::Held(n) if urgent => f"escalate {n}",
              Order::Held(n) => f"held {n}",
              Order::Pending | Order::Done => "no action",
          }
      }
      fn reply(code: str) -> str {
          match code {
              "OK" | "ACK" => "accepted",
              "BUSY" => "retry",
              _ => "unknown",
          }
      }
      fn main() {
          io::println(queue(-2147483648, false));
          io::println(queue(-1, false));
          io::println(queue(0, true));
          io::println(queue(4, false));
          io::println(queue(5, false));
          io::println(queue(5, true));
          io::println(queue(8, false));
          io::println(queue(9, true));
          io::println(queue(2147483647, false));
          io::println(order(Order::Held(-1), true));
          io::println(order(Order::Held(3), true));
          io::println(order(Order::Held(3), false));
          io::println(order(Order::Done, true));
          io::println(reply("ACK"));
          io::println(reply("ack"));
          io::println(reply("BUSY"));
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 0이다
    그리고 진단이 없다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      invalid
      invalid
      empty
      ready
      waiting
      paused
      ready
      waiting
      waiting
      invalid
      escalate 3
      held 3
      no action
      accepted
      unknown
      retry
      """
    그리고 세 실행기의 결과가 같다
