# language: ko
# 위해 행에 연결한 사례: case:range-boundaries·case:f32-range-boundaries(정수 0..=350·0..350·-2..2와 binary32 0.0..=100.0·
# 0.0..100.0의 `new` 결과를 Ok·Err 판정 단언으로 AST에서 확인), case:range-constant·case:f32-range-constant(범위 밖 상수 `of`를
# check·AST run이 인자 위치의 E_TYPE으로 거부), CL-12(설계만).
# 이 파일이 그 사례 밖에서 더 보는 것: 0이 아닌 하한과 기반 타입의 최댓값(65535), `?`로 넘긴 범위 오류가 검사 호출의 행·열을 담고
# 뒤의 문장을 건너뛴다는 것, 같은 함수가 범위 안의 값은 그대로 전달한다는 짝, binary32에서 10진 표기가 아니라 반올림한 값으로
# 판정한다는 것(100보다 작은 10진수가 100으로 반올림되면 제외 상한에서 거부, 100과 다음 binary32의 중간점은 100으로 반올림되어
# 포함 상한에서 받힘), 상수 생성 거부가 세 실행기에서도 실행 전에 일어나고 범위 안의 상수(포함 상한 포함)는 받힌다는 것이다.
@HZ-P0-11
기능: 범위 타입의 생성 시 경계 검사
  통제: 범위 타입 생성 시 선언한 경계로 값을 검사한다. 정수와 binary32의 포함 상한·제외 상한 및 상수 생성 거부를 대조한다.
  구절 1: 범위 타입 생성 시 선언한 경계로 값을 검사한다
  구절 2: 정수의 포함 상한과 제외 상한을 대조한다
  구절 3: binary32의 포함 상한과 제외 상한을 대조한다
  구절 4: 정수와 binary32의 상수 생성 거부를 대조한다

  @구절-1
  시나리오 개요: <기반> 범위 <범위>에 <값>을 넣어 만들면 <판정>
    조건 다음 Salus 소스가 있다
      """
      module t;
      type Reading = <기반> in <범위>;
      fn admit(raw: <기반>) -> Result<Reading> {
          let value = Reading::new(raw)?;
          io::println("admitted");
          Ok(value)
      }
      fn main() {
          match admit(<값>) {
              Ok(_) => io::println("stored"),
              Err(Error::OutOfRange(_, line, column)) => io::println(f"out of range at {line}:{column}"),
          }
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <출력>
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 기반   | 범위        | 값                 | 판정                                       | 출력                 |
      | u16    | 30..=250    | 29                 | 하한 아래라 범위 오류로 넘기고 뒤를 건너뛴다 | out of range at 4:17 |
      | u16    | 30..=250    | 30                 | 하한과 같아 받는다                         | admitted\nstored     |
      | u16    | 30..=250    | 65535              | 기반 타입에는 들어가도 범위 오류다         | out of range at 4:17 |
      | i32    | -10..10     | -11                | 음수 하한 아래라 범위 오류다               | out of range at 4:17 |
      | i32    | -10..10     | -10                | 음수 하한과 같아 받는다                    | admitted\nstored     |
      | f32[%] | 0.0..=100.0 | -0.5[%]            | 실수 하한 아래라 범위 오류다               | out of range at 4:17 |
      | f32[%] | 0.0..=100.0 | 0.0[%]             | 실수 하한과 같아 받는다                    | admitted\nstored     |
      | f32[%] | 0.0..=100.0 | f32::NAN as f32[%] | NaN은 범위 안이 아니어서 범위 오류다       | out of range at 4:17 |
      | f32[%] | 0.0..=100.0 | 42.5[%]            | 범위 안이라 받는다                         | admitted\nstored     |

  @구절-2
  시나리오 개요: 정수 범위 <범위>는 <값>을 <판정>
    조건 다음 Salus 소스가 있다
      """
      module t;
      type Reading = <기반> in <범위>;
      fn admit(raw: <기반>) -> Result<Reading> {
          let value = Reading::new(raw)?;
          io::println("admitted");
          Ok(value)
      }
      fn main() {
          match admit(<값>) {
              Ok(_) => io::println("stored"),
              Err(Error::OutOfRange(_, line, column)) => io::println(f"out of range at {line}:{column}"),
          }
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <출력>
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 기반 | 범위    | 값  | 판정                      | 출력                 |
      | u16  | 0..=350 | 350 | 포함 상한이라 받는다      | admitted\nstored     |
      | u16  | 0..=350 | 351 | 포함 상한 위라 거부한다   | out of range at 4:17 |
      | u16  | 0..350  | 349 | 제외 상한 아래라 받는다   | admitted\nstored     |
      | u16  | 0..350  | 350 | 제외 상한이라 거부한다    | out of range at 4:17 |
      | i32  | -2..2   | 1   | 제외 상한 아래라 받는다   | admitted\nstored     |
      | i32  | -2..2   | 2   | 제외 상한이라 거부한다    | out of range at 4:17 |

  @구절-3
  시나리오 개요: binary32 범위 <범위>는 <값>(<설명>)을 <판정>
    조건 다음 Salus 소스가 있다
      """
      module t;
      type Reading = f32[%] in <범위>;
      fn admit(raw: f32[%]) -> Result<Reading> {
          let value = Reading::new(raw)?;
          io::println("admitted");
          Ok(value)
      }
      fn main() {
          match admit(<값>) {
              Ok(_) => io::println("stored"),
              Err(Error::OutOfRange(_, line, column)) => io::println(f"out of range at {line}:{column}"),
          }
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <출력>
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 범위        | 값                         | 설명                                     | 판정                    | 출력                 |
      | 0.0..=100.0 | 100.0[%]                   | 상한 그대로                              | 포함 상한이라 받는다    | admitted\nstored     |
      | 0.0..=100.0 | 100.000004[%]              | 100 다음의 binary32로 반올림된다          | 포함 상한 위라 거부한다 | out of range at 4:17 |
      | 0.0..=100.0 | 100.000003814697265625[%]  | 100과 다음 binary32의 중간점, 100으로 반올림된다 | 반올림한 값으로 받는다  | admitted\nstored     |
      | 0.0..100.0  | 99.99999237060546875[%]    | 100 바로 아래의 binary32                 | 제외 상한 아래라 받는다 | admitted\nstored     |
      | 0.0..100.0  | 100.0[%]                   | 상한 그대로                              | 제외 상한이라 거부한다  | out of range at 4:17 |
      | 0.0..100.0  | 99.999999[%]               | 100보다 작은 10진수지만 100으로 반올림된다 | 반올림한 값으로 거부한다 | out of range at 4:17 |

  @구절-4
  시나리오 개요: <기반> 범위 <범위> 밖의 상수 <값>을 of로 만들면 실행 전에 인자 위치의 E_TYPE으로 거부한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      type Reading = <기반> in <범위>;
      const LIMIT: Reading = Reading::of(<값>);
      fn main() {
          io::println("start");
          io::println(LIMIT == LIMIT);
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 3행 36열의 E_TYPE이다
    그리고 진단 설명에 "constant is outside `Reading` range" 문자열이 있다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 진단은 3행 36열의 E_TYPE이다
    그리고 세 실행기의 결과가 같다

    예:
      | 기반   | 범위        | 값            |
      | u16    | 0..=350     | 351           |
      | u16    | 0..350      | 350           |
      | i32    | -2..2       | -3            |
      | f32[%] | 0.0..=100.0 | 100.000004[%] |
      | f32[%] | 0.0..100.0  | 100.0[%]      |

  @구절-4
  시나리오 개요: <기반> 범위 <범위> 안의 상수 <값>은 of로 만들어 세 실행기에서 쓸 수 있다
    조건 다음 Salus 소스가 있다
      """
      module t;
      type Reading = <기반> in <범위>;
      const LIMIT: Reading = Reading::of(<값>);
      fn main() {
          io::println("start");
          io::println(LIMIT == LIMIT);
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      start
      true
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 기반   | 범위        | 값       |
      | u16    | 0..=350     | 350      |
      | u16    | 0..350      | 349      |
      | i32    | -2..2       | -2       |
      | f32[%] | 0.0..=100.0 | 100.0[%] |
      | f32[%] | 0.0..100.0  | 0.0[%]   |
