# 시작하기

> **언어**: [English](getting-started.md) | **한국어**

Salus 프로토타입을 빌드하고 첫 프로그램을 검사·실행·테스트·빌드하는 과정까지 다룹니다. 처음부터 끝까지 따라 하는 데 약 10분 정도 걸립니다.

![Salus 개발 및 검증 워크플로](../images/diagrams/dev-workflow-lifecycle.ko.svg)

## 준비물

| 도구 | 용도 | 없으면 |
|---|---|---|
| C++20 컴파일러(`clang++` 또는 `g++`)와 GNU Make 3.81 이상 | `salus` 프로토타입 빌드 | 시작할 수 없음 |
| `clang++` | `salus build` 및 `salus test --engines=both`의 네이티브 실행 파일 생성 | 인터프리터(`run`, `debug`, `repl`)만 사용 가능 |
| Python 3.9 이상 | 저장소의 검증 스크립트(`tools/verify.py`) 실행 | 언어 사용에는 불필요 |
| Git | `salus trace --impact` | 해당 명령만 사용 불가 |

검증된 환경은 Linux x86-64(`x86_64-unknown-linux-gnu`), Linux arm64(`aarch64-unknown-linux-gnu`), macOS arm64(`aarch64-apple-darwin`)입니다. Windows 네이티브 빌드는 지원하지 않으며 fail-closed로 차단됩니다(`ADR-013`; WSL2 또는 Linux Docker 사용). [플랫폼 지원 등급](../container.ko.md#플랫폼-지원-등급)

## 배포본 설치하기

플랫폼에 맞는 배포 아카이브를 압축 해제한 뒤, 아카이브 루트에서 `install.sh`를 실행합니다.

```sh
tar -xzf salus-<플랫폼>.tar.gz
cd salus-<플랫폼>
./install.sh                  # 기본 경로 ~/.local 에 설치 (또는 --prefix /usr/local 지정)
```

`install.sh`를 쓰지 않는다면 압축을 푼 디렉터리에서 `bin/`과 `share/salus/`를 분리하지 말고 함께 둔 채 `<압축해제경로>/bin`을 `PATH`에 추가합니다. `share/salus/` 없이 `bin/salus`만 복사하면 `salus.*` 표준 라이브러리 모듈을 찾지 못해 `E_MODULE_NOT_FOUND`가 발생하므로, 표준 prefix에 `share/salus/`를 함께 설치하거나 `SALUS_STDLIB_DIR` / `SALUS_HOME`을 설정해야 합니다.

## 빌드하기

저장소 루트(`README.md`와 `compiler/`가 있는 디렉터리)에서 다음 명령을 실행합니다.

```sh
make -C compiler/prototype
alias salus="$PWD/compiler/prototype/build/salus"
salus --help
```

이 안내서의 모든 명령은 저장소 루트에서 위 별칭(alias)을 설정해 실행한다고 가정합니다. 별칭(alias)을 지정하지 않았다면 `salus` 대신 `compiler/prototype/build/salus`를 입력합니다.

설치가 올바른지 한 번에 확인하려면 검증 스크립트를 실행합니다. 마지막 줄에 `자동 검증 통과 · 검수 사례 58/58건 통과`가 출력되면 준비가 완료된 것입니다.

```sh
python3 -IB tools/verify.py
```

## 첫 프로그램

`hello.sal` 파일을 만들고 다음 코드를 작성합니다.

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

- 파일의 첫 번째 선언은 반드시 `module 이름;`이어야 합니다. 생략하면 `E_SYNTAX` 오류가 발생합니다.
- 프로그램 실행은 `main` 함수에서 시작합니다.
- `f"..."` 문자열은 중괄호 안의 표현식을 평가해 문자열에 보간합니다. `f` 접두어가 없으면 중괄호가 문자 그대로 출력됩니다.

## 검사, 실행, 빌드

동일한 소스 코드를 세 가지 방식으로 실행할 수 있습니다. 3개 실행 엔진의 출력과 종료 코드는 모두 같아야 합니다.

```sh
salus check hello.sal                 # 정적 검사만 한다. 통과하면 출력 없이 종료 코드 0이다
salus run hello.sal                   # 검사한 뒤 MIR 인터프리터로 실행한다 (기본값)
salus run --engine ast hello.sal      # 검사한 뒤 AST 인터프리터로 실행한다
salus build -o hello hello.sal        # MIR을 LLVM으로 내려 실행 파일을 만든다(clang++ 필요)
./hello
```

| 방식 | 언제 쓰나 |
|---|---|
| `run` (MIR VM) | 기본 무컴파일 인터프리터로, 디버거 및 실행 기록 기능과 동일한 MIR 실행 엔진(VM)에서 실행합니다. |
| `run --engine ast` | AST 참조 인터프리터에서 실행합니다. |
| `build` | 컴파일러나 소스 파일 없이 단독으로 실행 가능한 바이너리를 생성합니다. CPU job이 실제 워커 스레드에서 실행됩니다. |

`check`를 통과한 소스라도 MIR lowering 단계에서 아직 지원하지 않는 구문을 만나면 `run`, `build`, `debug`가 `E_MIR` 오류로 해당 위치를 알려 줍니다. 이 경우에는 `salus run --engine ast`를 사용합니다.

## 오류 읽기

진단 메시지는 `파일:행:열: [코드] 설명` 형식을 따릅니다. 다음 예제는 밀리그램(`mg`)과 그램(`g`)을 변환 없이 그대로 더하는 코드입니다.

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

진단 메시지가 안내하는 대로 오른쪽 값을 `0.75[g] as f64[mg]`로 수정하면 `1000 mg`이 출력됩니다. 정적 진단이 하나라도 발생하면 프로그램은 실행되지 않고 종료 코드 1로 끝납니다. 각 진단 코드별 원인과 해결 방법은 [진단 해결하기](diagnostics.ko.md)에서 확인할 수 있습니다.

여러 오류를 한 번에 확인하려면 `salus check --max-errors 50 파일.sal`을 실행합니다. 기본값은 첫 번째 오류 하나만 출력하고 중단합니다.

## 테스트 한 개 붙이기

테스트는 인자가 없는 함수에 `#[test]` 속성을 붙여 같은 파일 안에 작성합니다.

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
salus test rate.sal                   # MIR 인터프리터에서 실행한다 (기본값)
salus test --engines=both rate.sal    # AST·MIR·네이티브에서 실행하고 결과를 대조한다
```

마지막 줄에 `1 passed, 0 failed, 0 errors`가 출력되면 통과입니다. `--engines=both` 옵션은 3개 실행 엔진의 출력, 반환값, 패닉 위치 중 하나라도 다르면 `E_TEST_DIFF` 오류를 보고합니다.

## VS Code 및 Antigravity에서 쓰기

저장소는 [`.vscode/launch.json`](../../.vscode/launch.json), [`.vscode/tasks.json`](../../.vscode/tasks.json), [`.vscode/extensions.json`](../../.vscode/extensions.json)에 공용 **실행 및 디버그(Run and Debug)**·작업·권장 확장 구성을 제공합니다. 배포 아카이브(`editors/vscode/`, `share/salus/vscode/`)와 GitHub Releases에도 플랫폼별 서명된 `.vsix` 확장(`linux-x64`, `linux-arm64`, `darwin-arm64`)이 함께 포함됩니다.

배포된 `.vsix` 패키지를 바로 설치하려면 다음 명령을 사용합니다.

```sh
code --install-extension salus-<플랫폼>-<버전>.vsix   # VS Code
agy --install-extension salus-<플랫폼>-<버전>.vsix    # Antigravity (또는 확장 메뉴의 VSIX에서 설치)
```

소스에서 직접 VSIX 패키지를 빌드해 설치하려면 Node.js 22 이상과 npm이 필요합니다. 패키징 명령은 현재 장비용 `salus` 바이너리와 `libsalus_rt.a`, `share/salus/stdlib` 및 `runtime/abi`를 함께 묶어 `.vsix`를 생성합니다.

```sh
cd editors/vscode
npm ci
npm run package                                 # salus-<플랫폼>-<버전>.vsix를 만든다
code --install-extension "$(ls -t salus-*.vsix | head -n 1)"    # 방금 만든 파일 하나를 설치한다
```

`--install-extension`에는 파일 하나만 인자로 전달해야 합니다. 폴더에 이전 버전의 VSIX 파일이 남아 있으면 `salus-*.vsix`처럼 여러 파일에 일치하는 와일드카드 표기가 잘못된 버전을 설치할 수 있으므로, 위 명령처럼 가장 최근 파일을 선택하거나 패키지 명령이 출력한 파일 이름을 그대로 지정합니다.

VS Code나 Antigravity에서 저장소 또는 `.sal` / `.salproj` 파일을 열면:

- 편집하는 동안 진단 결과가 **문제(Problems)** 패널에 표시되며, 오른쪽 위의 **▶ 현재 파일 실행** 버튼으로 바로 실행할 수 있습니다.
- **실행 및 디버그(Run and Debug)** 패널(`Cmd/Ctrl+Shift+D`)에서 `.vscode/launch.json`에 등록된 **Salus: Debug Active File (MIR)**(**F5**), **Salus: Run Active File (AST)**, **Salus: Build & Run Active File (Native)**, **Salus Extension: Launch Extension Host**, **C++ Compiler: Debug salus CLI (LLDB)** 구성을 선택해 바로 실행하거나 디버깅할 수 있습니다. 자세한 기능은 [확장 설명서](../../editors/vscode/README.ko.md)를 참고합니다.

## 다음에 읽을 것

- 문법을 순서대로 익히려면: [언어 둘러보기](language.ko.md)
- 단위·소유권·PHI 보호 값(`Phi<T>`) 같은 안전 기능은: [안전을 위한 타입](safety.ko.md)
- 저장소의 실행 예제 목록은: [`examples/`](../../examples/) 및 [언어 실습](../../examples/language/README.ko.md)
