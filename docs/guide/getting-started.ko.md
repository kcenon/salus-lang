# 시작하기

> **언어**: [English](getting-started.md) | **한국어**

시제품을 빌드하고 첫 프로그램을 검사·실행·테스트·빌드하는 데까지 다룬다. 끝까지 따라 하는 데 10분쯤 걸린다.

![Salus 개발 및 검증 워크플로](../images/diagrams/dev-workflow-lifecycle.ko.svg)

## 준비물

| 도구 | 용도 | 없으면 |
|---|---|---|
| C++20 컴파일러(`clang++` 또는 `g++`)와 GNU Make 3.81 이상 | 시제품 `salus` 빌드 | 시작할 수 없다 |
| `clang++` | `salus build`와 `salus test --engines=both`의 네이티브 실행 파일 | 인터프리터(`run`, `debug`, `repl`)만 쓸 수 있다 |
| Python 3.9 이상 | 저장소의 검수 스크립트(`tools/verify.py`) | 언어 사용에는 필요 없다 |
| Git | `salus trace --impact` | 그 명령만 쓸 수 없다 |

시험한 환경은 macOS arm64와 Linux x86-64다. 다른 환경에서의 동작은 확인하지 않았다.

## 빌드하기

저장소 루트(`README.md`와 `compiler/`가 있는 디렉터리)에서 실행한다.

```sh
make -C compiler/prototype
alias salus="$PWD/compiler/prototype/build/salus"
salus --help
```

이 안내서의 명령은 모두 저장소 루트에서 위 별칭으로 실행한다고 가정한다. 별칭을 쓰지 않으면 `salus` 자리에 `compiler/prototype/build/salus`를 쓴다.

설치가 맞는지 한 번에 확인하려면 검수 스크립트를 실행한다. 마지막에 `자동 검증 통과 · 검수 사례 55/55건 통과`가 나오면 된다(2026-11-26 기준).

```sh
python3 -IB tools/verify.py
```

## 첫 프로그램

`hello.sal`이라는 파일을 만들고 다음을 적는다.

```salus
module hello;

fn main() {
    let name = "Salus";
    io::println(f"안녕, {name}!");
}
```

```text
안녕, Salus!
```

- 파일의 첫 선언은 `module 이름;`이다. 빠뜨리면 `E_SYNTAX`가 난다.
- 실행은 `main`에서 시작한다.
- `f"..."`는 중괄호 안의 식을 문자열에 넣는다. `f`가 없으면 중괄호까지 그대로 출력한다.

## 검사, 실행, 빌드

같은 소스를 세 가지 방식으로 실행할 수 있다. 세 방식의 출력과 종료 코드는 같아야 한다.

```sh
salus check hello.sal                 # 정적 검사만 한다. 통과하면 출력 없이 종료 코드 0이다
salus run hello.sal                   # 검사한 뒤 AST 인터프리터로 실행한다
salus run --engine mir hello.sal      # 검사한 뒤 MIR 인터프리터로 실행한다
salus build -o hello hello.sal        # MIR을 LLVM으로 내려 실행 파일을 만든다(clang++ 필요)
./hello
```

| 방식 | 언제 쓰나 |
|---|---|
| `run`(AST) | 가장 빨리 실행해 본다. 시제품의 모든 문법을 지원한다 |
| `run --engine mir` | 디버거·실행 기록과 같은 실행기로 실행한다 |
| `build` | 컴파일러와 소스 없이 실행할 파일을 만든다. CPU 잡이 실제 워커 스레드에서 돈다 |

`check`를 통과한 소스에서 MIR 변환기가 아직 지원하지 않는 구문을 만나면 `run --engine mir`와 `build`가 `E_MIR`로 위치를 알려 준다. 그때는 AST 실행을 쓴다.

## 오류 읽기

진단은 `파일:행:열: [코드] 설명` 형식이다. 다음 소스는 밀리그램과 그램을 그대로 더한다.

```salus
module dose;

fn main() {
    let total = 250.0[mg] + 0.75[g]; // expect-error: E_UNIT
    io::println(total);
}
```

```text
dose.sal:4:27: [E_UNIT] cannot add f64[mg] and f64[g]; both measure the same dimension at a different scale and Salus never converts implicitly; convert explicitly with `as f64[mg]`
```

메시지가 알려 주는 대로 오른쪽 값을 `0.75[g] as f64[mg]`로 바꾸면 `1000 mg`을 출력한다. 정적 진단이 하나라도 있으면 프로그램은 실행되지 않고 종료 코드는 1이다. 진단 코드별 원인과 고치는 방법은 [진단 해결하기](diagnostics.ko.md)에 있다.

여러 오류를 한 번에 보려면 `salus check --max-errors 50 파일.sal`을 쓴다. 기본값은 첫 오류 하나다.

## 테스트 한 개 붙이기

테스트는 인자 없는 함수에 `#[test]`를 붙여 같은 파일에 쓴다.

```salus
module rate;

fn ml_per_hour(volume: f64[mL], duration: f64[h]) -> f64[mL/h] {
    volume / duration
}

fn main() {
    io::println(ml_per_hour(500[mL], 4[h]));
}

#[test]
fn divides_volume_by_time() {
    assert(ml_per_hour(500[mL], 4[h]) == 125[mL/h]);
    assert(ml_per_hour(0[mL], 1[h]) == 0[mL/h]);
}
```

```text
125 mL/h
```

```sh
salus test rate.sal                   # AST 인터프리터에서 실행한다
salus test --engines=both rate.sal    # AST·MIR·네이티브에서 실행하고 결과를 대조한다
```

마지막 줄이 `1 passed, 0 failed, 0 errors`이면 통과다. `--engines=both`는 세 실행기의 출력·반환값·패닉 위치가 하나라도 다르면 `E_TEST_DIFF`로 알린다.

## VS Code에서 쓰기

확장 패키지(VSIX)는 Git으로 추적하지 않으므로 새로 받은 저장소에는 없다. Node.js 22 이상과 npm으로 직접 만든 뒤 설치한다. 패키지 명령은 현재 장비용 `salus`를 새로 빌드해 확장에 넣는다.

```sh
cd editors/vscode
npm ci
npm run package                                 # salus-<플랫폼>-<버전>.vsix를 만든다
code --install-extension "$(ls -t salus-*.vsix | head -n 1)"    # 방금 만든 파일 하나를 설치한다
```

`--install-extension`에는 파일 하나만 준다. 폴더에 이전 버전의 VSIX가 함께 있으면 `salus-*.vsix`처럼 여러 파일에 맞는 표기는 엉뚱한 버전을 설치하므로, 위처럼 가장 최근 파일을 고르거나 패키지 명령이 출력한 파일 이름을 그대로 적는다.

배포받은 VSIX가 따로 있으면 `code --install-extension 파일.vsix`로 바로 설치한다.

`.sal` 파일을 열면 편집 중에 진단이 **문제** 패널에 나오고, 오른쪽 위 **▶ 현재 파일 실행**으로 실행한다. **F5**는 MIR 디버거를 연다. 자세한 기능은 [확장 설명서](../../editors/vscode/README.ko.md)에 있다.

## 다음에 읽을 것

- 문법을 차례로 익히려면 [언어 둘러보기](language.ko.md)
- 단위·소유권·보호 값 같은 안전 기능은 [안전을 위한 타입](safety.ko.md)
- 저장소의 실행 예제 목록은 [`examples/`](../../examples/)와 [언어 실습](../../examples/language/README.ko.md)
