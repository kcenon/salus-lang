# language: ko
# 위해 행에 연결한 사례: case:integer-unit-loss(함수 안의 `elapsed as i32[s]`(1500 ms)를 check·AST run이 E_UNIT으로 거부).
# 이 파일이 그 사례 밖에서 더 보는 것: 나머지가 없는 값(2000 ms)도 거부한다는 것(값이 아니라 단위로 판정한다), 다른 단위 쌍
# (s → min, mg → g), 세 실행기도 check와 같은 위치의 E_UNIT으로 실행 전에 거부한다는 것, 그리고 거부가 나누는 환산에만 걸린다는 대조(작은 단위로 곱하는 환산은 받아 세 실행기에서 같은 값을 낸다).
# 정수 환산의 배율과 넘침은 tests/unit·tests/g2가 따로 보지만 이 위해 행에는 연결되어 있지 않다.
@HZ-P0-12
기능: 정수 단위 환산의 나머지 손실 거부
  통제: 큰 단위로 나누는 정수 `as`를 거부한다. 호출자가 검사 환산이나 반올림 방식을 선택한다.
  구절 1: 큰 단위로 나누는 정수 as를 거부한다
  구절 2: 호출자가 검사 환산이나 반올림 방식을 선택한다

  @구절-1
  시나리오 개요: 정수 수량을 큰 단위로 as 환산하면(<값> <작은 단위> → <큰 단위>) 값과 상관없이 실행 전에 E_UNIT으로 거부한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let amount: i32[<작은 단위>] = <값>[<작은 단위>];
          io::println("before");
          io::println(amount as i32[<큰 단위>]);
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 5행 24열의 E_UNIT이다
    그리고 진단 설명에 "remainder" 문자열이 있다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 진단은 5행 24열의 E_UNIT이다
    그리고 진단 설명에 "remainder" 문자열이 있다
    그리고 세 실행기의 결과가 같다

    예:
      | 작은 단위 | 큰 단위 | 값   |
      | ms        | s       | 1500 |
      | ms        | s       | 2000 |
      | s         | min     | 120  |
      | mg        | g       | 3000 |

  @구절-1
  시나리오 개요: 작은 단위로 곱하는 정수 as 환산(<값> <큰 단위> → <작은 단위>)은 받아 세 실행기에서 같은 값을 낸다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let amount: i32[<큰 단위>] = <값>[<큰 단위>];
          io::println(amount as i32[<작은 단위>]);
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <결과>
      """
    그리고 세 실행기의 결과가 같다

    예:
      | 큰 단위 | 작은 단위 | 값 | 결과    |
      | s       | ms        | 2  | 2000 ms |
      | min     | s         | 3  | 180 s   |
      | g       | mg        | 4  | 4000 mg |

  @구절-2
  시나리오 개요: 호출자가 checked_convert를 고르면(<값> <작은 단위> → <큰 단위>) 나누어떨어질 때만 Some을, 나머지와 넘침은 None을 돌려준다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let amount: <타입>[<작은 단위>] = <값>[<작은 단위>];
          match amount.checked_convert::<<타입>[<큰 단위>]>() {
              Option::Some(converted) => io::println(converted),
              Option::None => io::println("none"),
          }
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <결과>
      """
    그리고 세 실행기의 결과가 같다

    예:
      | 타입 | 작은 단위 | 큰 단위 | 값      | 결과 |
      | i32  | ms        | s       | 2000    | 2 s  |
      | i32  | ms        | s       | -2000   | -2 s |
      | i32  | ms        | s       | 1500    | none |
      | i32  | s         | min     | 120     | 2 min |
      | i64  | mg        | g       | 3000    | 3 g  |
      | i32  | s         | ms      | 3000000 | none |

  @구절-2
  시나리오 개요: 호출자가 round_convert에 RoundingMode::<방식>을 지정하면(<값> ms → s) 세 실행기에서 지정한 방식으로 반올림한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let amount: i32[ms] = <값>[ms];
          match amount.round_convert::<<대상>>(RoundingMode::<방식>) {
              Option::Some(converted) => io::println(converted),
              Option::None => io::println("none"),
          }
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <결과>
      """
    그리고 세 실행기의 결과가 같다

    예:
      | 값    | 대상   | 방식     | 결과 |
      | 1500  | i32[s] | Trunc    | 1 s  |
      | 1500  | i32[s] | Floor    | 1 s  |
      | 1500  | i32[s] | Ceil     | 2 s  |
      | 1500  | i32[s] | HalfUp   | 2 s  |
      | 1500  | i32[s] | HalfEven | 2 s  |
      | 2500  | i32[s] | HalfEven | 2 s  |
      | -1500 | i32[s] | Trunc    | -1 s |
      | -1500 | i32[s] | Floor    | -2 s |
      | -1500 | i32[s] | Ceil     | -1 s |
      | -1500 | i32[s] | HalfUp   | -2 s |
      | -1500 | i32[s] | HalfEven | -2 s |
      | -2500 | i32[s] | HalfEven | -2 s |

  @구절-2
  시나리오: round_convert도 대상 범위를 넘치면 None을 돌려주고 호환되지 않거나 원점이 다른 단위는 E_UNIT으로 거부한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let large: i32[s] = 3000000[s];
          match large.round_convert::<i32[ms]>(RoundingMode::HalfUp) {
              Option::Some(v) => io::println(v),
              Option::None => io::println("overflow-none"),
          }
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      overflow-none
      """
    그리고 세 실행기의 결과가 같다

  @구절-2
  시나리오 개요: checked_convert와 round_convert는 차원이 다르거나 원점이 다른 단위 환산을 E_UNIT으로 실행 전에 거부한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let amount: i32[<원본>] = 25[<원본>];
          let _ = <호출>;
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 4행 20열의 E_UNIT이다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 진단은 4행 20열의 E_UNIT이다
    그리고 세 실행기의 결과가 같다

    예:
      | 원본 | 호출                                                      |
      | mg   | amount.checked_convert::<i32[s]>()                        |
      | Cel  | amount.round_convert::<i32[K]>(RoundingMode::HalfEven)    |
