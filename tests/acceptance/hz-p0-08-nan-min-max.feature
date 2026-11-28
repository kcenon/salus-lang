# language: ko
# 위해 행에 연결한 사례: case:nan-min-max(tests/run/p0-nan-min-max.sal. 상수 NaN을 수신자와 인자 양쪽에 두고 `min`·`max`의
# 결과를 `is_nan()` 단언으로, 유한한 두 값의 결과를 `==` 단언으로 AST에서 확인).
# 이 파일이 그 사례 밖에서 더 보는 것: NaN이 함수 매개변수로 들어와 하한·상한으로 자르는 사용자 코드(`max(하한).min(상한)`과
# 그 순서를 바꾼 식)를 지나도 한계값이 아니라 NaN이 나온다는 것, 출력이 `nan`이라는 것, 같은 자르기 함수가 유한한 값은
# 하한·그대로·상한으로 고른다는 짝, 유한한 두 값을 수신자와 인자 양쪽 순서로 비교하는 것을 세 실행기에서 본다. 부호가 다른
# 0의 선택(docs/prereg/p1a-doc-typecheck.md의 "f64의 NaN과 경계 선택")은 이 통제의 문장에 없고 출력이 두 0을 모두 `0`으로
# 적어 이 파일에서 보지 않는다.
# 범위의 한계: 통제는 "실수"이지만 시나리오는 단위 없는 `f64`뿐이다. 시제품의 `f32`에는 `.min()`이 없고(E_NAME), 단위가 붙은
# `f64[mg]`의 `.min()`은 E_UNIT으로 거부된다. 출력 철자 `nan`은 설계가 정한 것이 아니라 구현에서 관찰한 표기다.
@HZ-P0-08
기능: 실수 min·max의 NaN 전파
  통제: 어느 피연산자가 NaN이든 NaN을 전파한다. 유한한 두 값도 함께 비교한다.
  구절 1: 어느 피연산자가 NaN이든 NaN을 전파한다
  구절 2: 유한한 두 값도 함께 비교한다

  @구절-1
  시나리오 개요: NaN 측정값이 <자리>에 오는 <식>은 한계값 대신 NaN을 낸다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn select(reading: f64, limit: f64) -> f64 {
          <식>
      }
      fn main() {
          let picked = select(f64::NAN, 4.0);
          io::println(picked);
          io::println(picked.is_nan());
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      nan
      true
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 자리                 | 식                             |
      | min의 수신자         | reading.min(limit)             |
      | min의 인자           | limit.min(reading)             |
      | max의 수신자         | reading.max(limit)             |
      | max의 인자           | limit.max(reading)             |
      | 두 피연산자          | reading.min(reading)           |
      | 하한·상한 자르기     | reading.max(0.0).min(limit)    |
      | 인자 쪽 자르기       | limit.min(0.0.max(reading))    |

  @구절-2
  시나리오 개요: 같은 자르기 함수는 유한한 측정값 <측정값>을 <결과>로 고른다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn clamp(reading: f64, low: f64, high: f64) -> f64 {
          reading.max(low).min(high)
      }
      fn main() {
          let picked = clamp(<측정값>, 0.0, 4.0);
          io::println(picked);
          io::println(picked.is_nan());
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <결과>
      false
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 측정값 | 결과 |
      | -1.5   | 0    |
      | 2.5    | 2.5  |
      | 7.25   | 4    |

  @구절-2
  시나리오 개요: 유한한 두 값 <a>와 <b>는 어느 쪽이 수신자여도 작은 값 <작은 값>과 큰 값 <큰 값>을 고른다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let a = <a>;
          let b = <b>;
          io::println(a.min(b));
          io::println(b.min(a));
          io::println(a.max(b));
          io::println(b.max(a));
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <작은 값>
      <작은 값>
      <큰 값>
      <큰 값>
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | a     | b    | 작은 값 | 큰 값 |
      | 2.0   | 4.0  | 2       | 4     |
      | -3.5  | 1.25 | -3.5    | 1.25  |
      | 5.0   | 5.0  | 5       | 5     |
