# language: ko
# 위해 행에 연결한 사례: case:unit-alias(tests/run/p0-unit-alias.sal. `1.0[mcg]`를 `f64[ug]`에 담아 `1.0[ug]`와 같다는 단언을
# AST에서 확인), case:forbidden-unit(tests/ui/p0-forbidden-unit.sal. 수량 리터럴 `1.0[cc]`를 check·AST run이 5:18 E_UNIT과
# `use 'mL' instead`로 거부).
# 이 파일이 그 사례 밖에서 더 보는 것: `mcg`가 출력·함수 인자·덧셈·복합 단위·정수 수량에서 `ug`로 읽히고 `mg`로 환산하면
# 1000분의 1이 된다는 것(`mg`나 다른 배율로 잘못 읽는 결함을 가른다), `mcg`와 `mg`의 비교는 다른 배율로 거부되며 그 진단이 `mcg`
# 쪽을 `f64[ug]`로 적는다는 것, `cc`를 타입 주석·복합 단위의 앞과 뒤·`as` 환산에서도 거부하고 진단이 단위 안의 글자 위치와
# `mL`를 함께 적는다는 것, 같은 자리에 `mL`를 쓴 짝은 받힌다는 것, 세 실행기도 실행 전에 같은 진단으로 거부한다는 것이다.
@HZ-P0-10
기능: 허용한 단위 별칭과 금지한 부피 약어
  통제: 허용한 `mcg`는 `ug`와 같은 값으로 읽고, 금지한 부피 약어 `cc`는 거부하며 `mL`를 제시한다.
  구절 1: 허용한 mcg는 ug와 같은 값으로 읽는다
  구절 2: 금지한 부피 약어 cc는 거부한다
  구절 3: cc를 거부할 때 mL를 제시한다

  @구절-1
  시나리오: mcg로 적은 양은 출력·인자·덧셈·복합 단위·정수 수량에서 같은 값의 ug로 읽히고 mg로 환산하면 1000분의 1이다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn record(dose: f64[ug]) -> f64[ug] { dose }
      fn main() {
          let dose: f64[ug] = 1.5[mcg];
          io::println(dose);
          io::println(record(2.0[mcg]));
          io::println(1.0[mcg] == 1.0[ug]);
          io::println(1.0[mcg] + 1.0[ug]);
          io::println(250.0[mcg] as f64[mg]);
          let rate: f64[ug/kg] = 3.0[mcg/kg];
          io::println(rate);
          let count: i32[ug] = 5[mcg];
          io::println(count);
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 0이다
    그리고 진단이 없다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      1.5 ug
      2 ug
      true
      2 ug
      0.25 mg
      3 ug/kg
      5 ug
      """
    그리고 세 실행기의 결과가 같다

  @구절-1
  시나리오: mcg와 mg는 같은 값으로 읽지 않아 비교를 배율이 다른 E_UNIT으로 거부하고 mcg 쪽을 f64[ug]로 적는다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          io::println(1000.0[mcg] == 1.0[mg]);
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 3행 29열의 E_UNIT이다
    그리고 진단 설명에 "expects f64[ug] but receives f64[mg]" 문자열이 있다

  @구절-2 @구절-3
  시나리오 개요: <자리>의 cc는 실행 전에 E_UNIT으로 거부하고 단위 '<단위>'의 <글자>번째 글자를 가리키며 mL를 제시한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn infuse(rate: f64[mL/h]) { io::println(rate); }
      fn main() {
          io::println("before");
          <문장>
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 5행 <열>열의 E_UNIT이다
    그리고 진단 설명에 "forbidden unit abbreviation 'cc' at character <글자> of unit '<단위>'; use 'mL' instead" 문자열이 있다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 진단은 5행 <열>열의 E_UNIT이다
    그리고 진단 설명에 "use 'mL' instead" 문자열이 있다
    그리고 세 실행기의 결과가 같다

    예:
      | 자리           | 문장                             | 열 | 단위  | 글자 |
      | 수량 리터럴    | let volume = 1.0[cc];            | 18 | cc    | 1    |
      | 타입 주석      | let volume: f64[cc] = 1.0[mL];   | 17 | cc    | 1    |
      | 복합 단위의 앞 | infuse(2.0[cc/h]);               | 12 | cc/h  | 1    |
      | 복합 단위의 뒤 | let density = 1.0[mg/cc];        | 19 | mg/cc | 4    |
      | as 환산        | let volume = 1.0[mL] as f64[cc]; | 26 | cc    | 1    |

  @구절-2
  시나리오 개요: 같은 자리(<자리>)에 mL를 쓰면 받아 세 실행기에서 같은 값을 낸다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn infuse(rate: f64[mL/h]) { io::println(rate); }
      fn main() {
          io::println("before");
          <문장>
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      before
      <출력>
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 자리           | 문장                                                     | 출력    |
      | 수량 리터럴    | let volume = 1.0[mL]; io::println(volume);               | 1 mL    |
      | 타입 주석      | let volume: f64[mL] = 1.0[mL]; io::println(volume);      | 1 mL    |
      | 복합 단위의 앞 | infuse(2.0[mL/h]);                                       | 2 mL/h  |
      | 복합 단위의 뒤 | let density = 1.0[mg/mL]; io::println(density);          | 1 mg/mL |
      | as 환산        | let volume = 1.0[L] as f64[mL]; io::println(volume);     | 1000 mL |
