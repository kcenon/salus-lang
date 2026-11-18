# Salus 시제품 사용법

시제품은 Salus 파일 하나를 검사하고 실행한다. 빌드에는 C++20을 지원하는 컴파일러(`clang++` 또는 `g++`)와 GNU Make 3.81 이상이 필요하다. 아래 명령은 `README.md`와 `compiler/`가 있는 저장소 루트에서 실행한다. [빌드 설정](../compiler/prototype/Makefile)

## 빌드하고 예제 실행하기

```sh
make -C compiler/prototype
compiler/prototype/build/salus --help
compiler/prototype/build/salus check examples/prototype.sal
compiler/prototype/build/salus run examples/prototype.sal
```

`check`는 파일 전체를 정적으로 검사한다. 성공하면 출력 없이 종료 코드 0을 돌려준다. `run`은 같은 검사를 거친 뒤 `main`을 실행한다. 위 예제의 출력은 다음과 같다.

```text
1 g
0 mm
accepted
```

첫 줄은 250 mg과 750 mg을 더해 그램으로 환산한 값이다. 둘째 줄은 RAS 점을 LPS 좌표계로 변환해 같은 위치의 두 점 사이에서 잰 거리다. 마지막 줄은 보호된 식별자를 담지 않은 로그 메시지다. [예제 소스](../examples/prototype.sal)

## 첫 파일에서 단위 오류 고치기

실습 파일을 저장할 경로를 만든다. 이후 명령도 같은 터미널에서 실행한다.

```sh
salus_work=$(mktemp -d)
printf '%s\n' "$salus_work/mass.sal"
```

아래 코드를 편집기에 붙여 넣고 방금 출력된 경로에 저장한다.

```salus
module mass;
import std.io;

export fn main() {
    let total = 250.0[mg] + (0.75[g] as f64[mg]);
    io::println(total as f64[g]);
}
```

```sh
compiler/prototype/build/salus check "$salus_work/mass.sal"
compiler/prototype/build/salus run "$salus_work/mass.sal"
```

출력은 `1 g`이다. 덧셈의 오른쪽에서 `0.75[g]`을 750 mg으로 환산했고, 출력할 때 합계를 다시 그램으로 바꿨다.

이제 편집기에서 덧셈을 `let total = 250.0[mg] + 0.75[g];`로 바꿔 저장하고 다음 두 줄을 실행한다.

```sh
compiler/prototype/build/salus check "$salus_work/mass.sal"
echo "$?"
```

첫 명령의 진단에는 `mass.sal:5:27: [E_UNIT]`이 나오고, 둘째 명령은 종료 코드 `1`을 출력한다. 시제품은 질량끼리 더할 때도 양쪽의 단위 표기를 맞추도록 요구한다. 오른쪽 항을 `(0.75[g] as f64[mg])`로 되돌려 저장하고 아래 명령을 실행하면 다시 `1 g`이 나온다.

```sh
compiler/prototype/build/salus run "$salus_work/mass.sal"
```

## 부호 있는 32비트 정수로 계산하기

함수의 매개변수와 반환 타입, 또는 `let`의 타입에 `i32`를 쓰면 10진 정수 리터럴과 사칙연산을 정수로 계산한다. 아래 파일을 앞에서 만든 실습 디렉터리에 `integers.sal`로 저장한다.

```salus
module integers;
fn half(n: i32) -> i32 { n / 2 }
fn main() {
    io::println(half(-7));
    io::println(-7 / 2);
}
```

`compiler/prototype/build/salus run "$salus_work/integers.sal"`을 실행하면 첫 줄은 `-3`, 둘째 줄은 `-3.5`다. 정수 나눗셈은 0 방향으로 절삭한다. 정수 타입을 지정하지 않은 숫자끼리의 식은 기존 시제품처럼 `f64`로 계산한다.

이미 `i32`인 피연산자가 있으면 반대쪽 정수 리터럴 식도 같은 타입을 취한다. `let n: i32 = 10;` 뒤의 `(7 / 2) + n`은 `13`이다. `n as f64`는 값을 정확히 보존하고 `n as f64[mg]`는 그 값에 mg을 붙인다. 소수점 또는 지수가 있는 리터럴과 이미 `f64`로 바인딩한 값을 `i32`에 대입하면 `E_TYPE`이 나온다.

`i32`의 범위는 −2,147,483,648부터 2,147,483,647까지다. 범위를 벗어난 정수 리터럴은 `check`에서 거부한다. 유효한 피연산자로 계산하다 범위를 넘거나 0으로 나누면 `run`이 해당 연산자에서 `E_RUNTIME`으로 종료한다. 아래 사례는 검사에 성공하고, 실행하면 `first`와 `second` 뒤에 4행 18열의 오류를 보고한다. [두 정수 패닉의 소스와 기대 결과](prereg/g2-coverage.md#정수-패닉-두-사례의-시제품-검증)

```sh
compiler/prototype/build/salus check review/g2-coverage/sources/div-zero.sal
compiler/prototype/build/salus run review/g2-coverage/sources/div-zero.sal
```

## 진단의 위치를 읽고 예제 고치기

진단은 표준 오류에 `파일:행:열: [진단 ID] 설명` 형식으로 나온다. 종료 코드 0은 성공, 1은 언어 진단이나 실행 오류, 2는 명령 인수나 파일 읽기 오류다. [진단 ID와 구현 범위](../spec/diagnostics.md)

세 오류 예제를 앞에서 만든 실습 디렉터리에 복사한다. 먼저 `frame.sal`을 검사해 `5:33: [E_SPACE]`가 표시되는 줄을 연다. 아래 표에 따라 복사본을 고친 뒤 같은 파일을 `run`으로 실행한다.

```sh
cp tests/prototype/cases/*.sal "$salus_work/"
compiler/prototype/build/salus check "$salus_work/frame.sal"
```

| 파일·행·열 | 진단 | 복사본에서 고칠 부분 | 고친 뒤 출력 |
|---|---|---|---|
| [unit.sal:5:22](../tests/prototype/cases/unit.sal) | `E_UNIT` | 질량과 시간을 더한 `mass + elapsed`를 `mass / elapsed`로 바꿔 초당 질량을 구한다. | `250 mg/s` |
| [frame.sal:5:33](../tests/prototype/cases/frame.sal) | `E_SPACE` | 출력 앞에 `let aligned = Affine::<Ras, Lps>::flip_xy() * other;`를 추가하고, 출력 식을 `origin.distance(aligned)`로 바꾼다. | `0 mm` |
| [phi.sal:4:26](../tests/prototype/cases/phi.sal) | `E_PHI` | 보호된 식별자 `id`를 보간하는 로그 행을 `log::info("accepted");`로 바꾼다. | `accepted` |

```sh
compiler/prototype/build/salus run "$salus_work/frame.sal"
```

## 더 실행해 보기

- 문자열 보간과 함수 선언을 연습하려면 `hello.sal`을 실행해 본다. [문법 안내의 첫 프로그램](02-syntax.md#21-첫-프로그램)
- 시제품을 변경한 뒤에는 Python 3가 있는 환경에서 `make -C compiler/prototype test`로 명령줄 회귀 시험을 실행한다. Rust 비교와 진단 파일럿의 준비물은 별도 안내에 있다. [회귀 시험](../tests/prototype/test_cli.py) · [파일럿 진행자 안내](prereg/prototype-diagnostics-pilot.md#진행자-실행-방법)
- 함수 인수의 평가 순서와 런타임 오류 직전 출력을 확인하려면 빌드 후 `python3 -IB tests/g2/test_prototype.py -v`를 실행한다. [G2 사례와 기대 결과](prereg/g2-coverage.md)
- 영상 게이트웨이·4패널 뷰어·주입 속도 예제와 `salus build --release`는 제품용 언어의 설계를 살펴볼 때 사용한다. [영상 게이트웨이](../examples/radiology_gateway.sal) · [뷰어](../examples/viewer_4panel.sal) · [주입 속도](../examples/infusion_rate.sal) · [제품 툴체인 설계](../README.md#제품-툴체인-설계)
- 문서의 예제를 편집했다면 주장 태그와 예상 진단이 올바른 행에 붙어 있는지 검사한다. [문서 검사 사용법](../tools/doccheck/README.md)
