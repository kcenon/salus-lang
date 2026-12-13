# language: ko
# 위해 행에 연결한 사례: case:frame(LPS 점과 RAS 점의 `distance`를 check·AST run이 5:33 E_SPACE로 거부),
# case:frame-fixed(`Affine::<Ras, Lps>::flip_xy()` 뒤의 거리 `0 mm`를 AST로 확인), CL-11의 주장 사례(선언·재대입·인자·반환·
# 필드·배열 원소·변환 입력·`as` 재표기·사용자 마커에서 좌표계를 섞으면 E_SPACE).
# 이 파일이 그 사례 밖에서 더 보는 것: 점 사이의 연산자(`+`·`-`·`==`)도 좌표계가 섞이면 E_SPACE로 거부하며, 좌표계가 같을 때의
# E_TYPE(점에 정의되지 않은 연산)과 코드가 다르다는 것, 세 실행기가 실행 전에 거부해 앞의 출력도 남지 않는다는 것, 같은
# 좌표계 짝의 거리는 받아 값이 맞는다는 것, 그리고 축 변환의 두 방향·z 보존·변환 없이 숫자만 옮겨 적은 오독(10 mm)과의
# 대조를 세 실행기에서 본다. 좌표계 혼용의 다른 진입점은 tests/claims/CL-11과 tests/prototype/test_cli.py에 있으나 이 위해
# 행에 연결된 것은 위의 두 사례뿐이다.
# 같은 좌표계 점의 `p - q`·`p + q`·`p == q`가 E_TYPE이라는 기대는 통제나 설계가 정한 것이 아니라 시제품의 현재 동작이다
# (06 §6.6은 점에 `distance`와 `Affine * 점`만 정의한다). 점 연산이 생기면 이 기대는 바뀐다. 그 대조의 목적은 좌표계를 섞은
# 경우에만 E_SPACE가 나온다는 것을 보이는 데 있다.
@HZ-P0-02
기능: 서로 다른 좌표계의 직접 연산 거부와 명시적 축 변환
  통제: 서로 다른 좌표계의 직접 연산을 거부한다. 예제의 축 변환 뒤에는 같은 지점 간 거리가 0 mm가 되어야 한다.
  구절 1: 서로 다른 좌표계의 직접 연산을 거부한다
  구절 2: 예제의 축 변환 뒤에는 같은 지점 간 거리가 0 mm가 되어야 한다

  @구절-1
  시나리오 개요: <왼쪽> 점과 <오른쪽> 점의 연산(<연산>)은 실행 전에 E_SPACE로 거부한다
    조건 다음 Salus 소스가 있다
      """
      module t;
      struct Voxel;
      struct World;
      fn main() {
          let p = Point3::<<왼쪽>>::new(3.0[mm], 4.0[mm], 12.0[mm]);
          let q = Point3::<<오른쪽>>::new(-3.0[mm], -4.0[mm], 12.0[mm]);
          io::println("before");
          io::println(<식>);
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 8행 <열>열의 E_SPACE이다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 1이다
    그리고 표준 출력은 비어 있다
    그리고 진단은 8행 <열>열의 E_SPACE이다
    그리고 세 실행기의 결과가 같다

    예:
      | 연산                 | 왼쪽  | 오른쪽 | 식                                | 열 |
      | 거리                 | Lps   | Ras    | p.distance(q)                     | 28 |
      | 거리                 | Ras   | Lps    | p.distance(q)                     | 28 |
      | 선언한 마커의 거리   | Voxel | World  | p.distance(q)                     | 28 |
      | 뺄셈                 | Lps   | Ras    | p - q                             | 19 |
      | 덧셈                 | Lps   | Ras    | p + q                             | 19 |
      | 같음 비교            | Lps   | Ras    | p == q                            | 19 |
      | 입력 좌표계가 다른 변환 | Lps | Ras    | Affine::<Ras, Lps>::flip_xy() * p | 47 |

  @구절-1
  시나리오 개요: 같은 좌표계(<좌표계>)의 두 점 사이 거리는 받아 세 실행기에서 같은 값을 낸다
    조건 다음 Salus 소스가 있다
      """
      module t;
      struct Voxel;
      fn main() {
          let p = Point3::<<좌표계>>::new(3.0[mm], 4.0[mm], 12.0[mm]);
          let q = Point3::<<좌표계>>::new(-3.0[mm], -4.0[mm], 12.0[mm]);
          io::println(p.distance(q));
      }
      """
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      10 mm
      """
    그리고 진단이 없다
    그리고 세 실행기의 결과가 같다

    예:
      | 좌표계 |
      | Lps    |
      | Ras    |
      | Voxel  |

  @구절-1
  시나리오 개요: 같은 좌표계 점의 연산(<연산>)은 좌표계가 아니라 점에 없는 연산이어서 E_SPACE가 아닌 E_TYPE이다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let p = Point3::<Lps>::new(3.0[mm], 4.0[mm], 12.0[mm]);
          let q = Point3::<Lps>::new(-3.0[mm], -4.0[mm], 12.0[mm]);
          io::println(<식>);
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 1이다
    그리고 진단은 5행 19열의 E_TYPE이다

    예:
      | 연산      | 식     |
      | 뺄셈      | p - q  |
      | 덧셈      | p + q  |
      | 같음 비교 | p == q |

  @구절-2
  시나리오: 같은 지점을 LPS와 RAS로 적은 두 점은 어느 방향으로 축을 변환해도 거리가 0 mm이고, 변환 없이 숫자만 옮기면 다른 거리가 나온다
    조건 다음 Salus 소스가 있다
      """
      module t;
      fn main() {
          let lps = Point3::<Lps>::new(3.0[mm], 4.0[mm], 12.0[mm]);
          let ras = Point3::<Ras>::new(-3.0[mm], -4.0[mm], 12.0[mm]);
          let ras_in_lps = Affine::<Ras, Lps>::flip_xy() * ras;
          io::println(lps.distance(ras_in_lps));
          let lps_in_ras = Affine::<Lps, Ras>::flip_xy() * lps;
          io::println(lps_in_ras.distance(ras));
          let origin = Point3::<Lps>::new(0.0[mm], 0.0[mm], 0.0[mm]);
          io::println(origin.distance(ras_in_lps));
          let copied = Point3::<Lps>::new(-3.0[mm], -4.0[mm], 12.0[mm]);
          io::println(lps.distance(copied));
      }
      """
    만일 처리계로 검사하면
    그러면 종료 코드는 0이다
    그리고 진단이 없다
    만일 세 실행기로 실행하면
    그러면 종료 코드는 0이다
    그리고 표준 출력은 다음과 같다
      """
      0 mm
      0 mm
      13 mm
      10 mm
      """
    그리고 세 실행기의 결과가 같다
