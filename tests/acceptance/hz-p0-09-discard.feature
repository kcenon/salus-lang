# language: ko
# 위해 행에 연결한 사례: case:unused-result·case:unused-owned-future·case:unused-async-call(Result 호출문, `async move` 문,
# 기다리지 않은 비동기 호출을 check·AST run이 문장 위치의 E_TYPE으로 거부), case:explicit-discard(`let _ =`로 버린 동기 Result
# 호출은 본문을 실행하고, 비동기 호출·소유 퓨처·비동기 메서드·비동기 클로저는 본문을 실행하지 않은 채 소유값을 정리하는 순서를
# AST에서 확인), CL-08의 주장 사례.
# 이 파일이 그 사례 밖에서 더 보는 것: 기다린 뒤의 Result 문과 이름에 묶고 읽지 않은 Result·소유 퓨처도 거부한다는 것, "정적으로"를
# 세 실행기가 실행 전에 거부해 앞의 출력과 함수 본문의 감사 줄이 남지 않는다는 관찰로 보는 것, 짝으로 처리한 결과(`?`·
# `.await?`·match·기다린 퓨처)는 받히고 실패가 호출자에게 실패로 닿는다는 것(위해 상황인 "실패가 처리된 것처럼 다음 단계가
# 진행된다"의 반대), 그리고 버림의 표기가 `let _ =` 하나라는 것(밑줄로 시작하는 이름, `var _ | _`, 타입을 적은 `_`는 거부)이다.
# 읽지 않은 Result를 담은 `var`에 다시 대입하는 것도 버림으로 거부하고, 처리한 뒤 다시 대입한 값의 실패는 호출자에게 닿는다(ANO-010).
# CL-08의 사례가 같은 거부 경로 여럿을 덮지만 위해 행에 연결된 것은 위의 네 사례다.
# 범위의 한계: 분해·필드 안쪽의 값은 보지 않는다. `let pair = (save(300), 1);`처럼 튜플 안에 넣은 Result는 check를 통과하는
# 알려진 한계다(02 §2.8, CL-08의 범위, ANO-006의 "범위 밖").
@HZ-P0-09
기능: 사용하지 않은 Result와 퓨처의 정적 거부와 명시적 버림
  통제: 사용하지 않은 결과를 정적으로 거부하고 의도적인 버림에는 명시적 표기를 요구한다.
  구절 1: 사용하지 않은 결과를 정적으로 거부한다
  구절 2: 의도적인 버림에는 명시적 표기를 요구한다

  @구절-1
  시나리오 개요: 결과를 쓰지 않은 문장(<경우>)은 실행 전에 E_TYPE으로 거부해 앞의 출력도 저장 함수의 본문도 실행되지 않는다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn save(raw: i32) -> Result<u8> {
          trace::audit("save");
          let byte = u8::try_from(raw)?;
          Ok(byte)
      }
      async fn send(raw: i32) -> Result<void> {
          trace::audit("send");
          let byte = u8::try_from(raw)?;
      }
      async fn step() -> Result<void> {
          io::println("before");
          <문장>
          io::println("after");
      }
      async fn main() {
          match step().await {
              Ok(()) => io::println("ok"),
              Err(_) => io::println("failed"),
          }
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 13행 <열>열의 E_TYPE이다
    그리고 진단 설명에 "<설명>" 문자열이 있다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 감사 줄이 없다
    그리고 진단은 13행 <열>열의 E_TYPE이다
    그리고 세 실행기의 결과가 같다

    예:
      | 경우                                 | 문장                                               | 열 | 설명                         |
      | Result를 내는 호출문                 | save(300);                                         | 5  | unused Result;               |
      | 기다린 뒤의 Result 문                | send(300).await;                                   | 15 | unused Result;               |
      | 이름에 묶고 읽지 않은 Result         | let kept = save(300);                              | 9  | unused Result bound to `kept` |
      | 소유 퓨처 문                         | async move { trace::audit("block"); };             | 5  | unused owned future;         |
      | 이름에 묶고 기다리지 않은 소유 퓨처  | let later = async move { trace::audit("block"); }; | 9  | unused owned future bound to `later` |
      | 읽지 않고 덮어쓴 var의 Result        | var kept = save(300); kept = save(7); kept?;       | 27 | unused Result in `kept` is overwritten |
      | 기다리지 않은 비동기 함수 호출       | send(300);                                         | 5  | is an async function         |

  @구절-1
  시나리오 개요: 결과를 처리한 문장(<경우>)은 받히고, 저장 실패가 호출자에게 실패로 닿는다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn save(raw: i32) -> Result<u8> {
          trace::audit("save");
          let byte = u8::try_from(raw)?;
          Ok(byte)
      }
      async fn send(raw: i32) -> Result<void> {
          trace::audit("send");
          let byte = u8::try_from(raw)?;
      }
      async fn step() -> Result<void> {
          io::println("before");
          <문장>
          io::println("after");
      }
      async fn main() {
          match step().await {
              Ok(()) => io::println("ok"),
              Err(_) => io::println("failed"),
          }
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 0이다
    그리고 진단이 없다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      <출력>
      """
    그리고 감사 줄은 차례대로 다음과 같다
      | <감사> |
    그리고 세 실행기의 결과가 같다

    예:
      | 경우                       | 문장                                                                        | 출력                         | 감사  |
      | ?로 넘긴 Result            | save(300)?;                                                                 | before\nfailed               | save  |
      | 기다리고 ?로 넘긴 Result   | send(300).await?;                                                           | before\nfailed               | send  |
      | match로 처리한 Result      | match save(300) { Ok(_) => io::println("stored"), Err(_) => io::println("handled") } | before\nhandled\nafter\nok | save  |
      | 이름에 묶고 기다린 소유 퓨처 | let later = async move { trace::audit("block"); }; later.await;           | before\nafter\nok            | block |
      | 처리한 뒤 다시 대입한 var의 Result | var kept: Result<u8> = Ok(7); kept?; kept = save(300); kept?;         | before\nfailed               | save  |

  @구절-2
  시나리오: let _ =로 일부러 버린 동기 Result는 받히고, 호출은 실행되며, 다음 문장으로 이어진다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn save(raw: i32) -> Result<u8> {
          trace::audit("save");
          let byte = u8::try_from(raw)?;
          Ok(byte)
      }
      fn main() {
          io::println("before");
          let _ = save(300);
          io::println("after");
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      before
      after
      """
    그리고 감사 줄은 차례대로 다음과 같다
      | save |
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

  @구절-2
  시나리오 개요: let _ =로 일부러 버린 <대상>은 받히고 본문을 실행하지 않는다
    조건 다음 Salus 소스가 있다
      """
      module t;
      async fn send(raw: i32) -> Result<void> {
          trace::audit("send");
          let byte = u8::try_from(raw)?;
      }
      async fn main() {
          io::println("before");
          <문장>
          io::println("after");
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      before
      after
      """
    그리고 감사 줄이 없다
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 대상             | 문장                                                   |
      | 비동기 함수 호출 | let _ = send(300);                                     |
      | 소유 퓨처        | let _ = async move { trace::audit("block"); };         |

  @구절-2
  시나리오 개요: 버림을 <표기>로 적으면 명시적 버림으로 보지 않고 E_TYPE으로 거부하며 let _ =를 안내한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn save(raw: i32) -> Result<u8> {
          trace::audit("save");
          let byte = u8::try_from(raw)?;
          Ok(byte)
      }
      fn main() {
          io::println("before");
          <문장>
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 9행 9열의 E_TYPE이다
    그리고 진단 설명에 "let _ =" 문자열이 있다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 감사 줄이 없다
    그리고 진단은 9행 9열의 E_TYPE이다
    그리고 세 실행기의 결과가 같다

    예:
      | 표기                   | 문장                           |
      | 밑줄로 시작하는 이름   | let _kept = save(300);         |
      | var의 대안 와일드카드  | var _ \| _ = save(300);        |
      | 타입을 적은 와일드카드 | let _: Result<u8> = save(300); |
