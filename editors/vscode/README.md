# Salus for VS Code

`.sal` 파일을 열면 **Salus** 언어 모드가 적용된다. 함수와 타입, 단위가 붙은 수치, 문자열 보간, 중첩 블록 주석을 구문에 맞춰 표시한다. 줄·블록 주석 전환, 괄호 자동 닫기와 들여쓰기를 지원한다.

새 `.sal` 파일에서 `sal-main`을 입력하고 제안을 선택하면 실행 가능한 예제가 생긴다. `sal-fn`은 인자와 반환 타입을 갖는 함수를 삽입한다. 상태 표시줄에서 현재 언어 모드를 확인할 수 있다.

## 설치

VS Code의 명령 팔레트에서 **Extensions: Install from VSIX...**를 실행한 뒤 `salus-0.2.0.vsix`를 선택한다. 저장소 루트의 터미널에서도 설치할 수 있다. [VS Code의 VSIX 설치 안내](https://code.visualstudio.com/docs/configure/extensions/extension-marketplace#_install-from-a-vsix)

```sh
code --install-extension editors/vscode/salus-0.2.0.vsix
make -C compiler/prototype
```

두 번째 명령은 린트에 쓰는 Salus 시제품 컴파일러를 빌드한다. C++20 컴파일러와 GNU Make가 필요하다. VS Code에서 이 저장소 폴더를 열면 확장이 빌드된 검사기를 찾는다.

## 편집 중 오류 확인하기

1. 신뢰한 작업 공간에서 `tests/prototype/cases/unit.sal`을 연다. 5행의 `mass + elapsed`에서 `+`에 밑줄이 생긴다. 마우스를 올리거나 **보기 → 문제**를 열면 질량과 시간을 더할 수 없다는 설명과 `E_UNIT` 코드가 보인다.
2. `+`를 `/`로 바꾸고 잠시 기다리면 저장 전에도 진단이 사라진다. 예제를 원래대로 두려면 실행 취소한다.
3. 명령 팔레트의 **Salus: 현재 파일 검사**로 즉시 다시 검사할 수 있다. 파일을 열거나 저장할 때도 검사한다.

린트는 현재 문서의 텍스트를 로컬 컴파일러의 `check`에 전달한다. 시제품이 지원하는 문법, 이름, 타입, 단위, 좌표계와 환자 식별자 보호 규칙을 검사하고 첫 오류의 위치와 설명을 표시한다. 설계 예제에는 시제품이 아직 지원하지 않는 문법이 있어 `E_SYNTAX`가 표시될 수 있다. 정수 오버플로 같은 실행 시점의 결과는 `salus run`으로 확인한다.

### 검사기 설정

| VS Code 설정 | 동작 |
|---|---|
| `salus.lint.enabled` | 기본값은 `true`다. `false`로 바꾸면 열린 문서의 Salus 진단도 지운다. |
| `salus.lint.compilerPath` | 기본값은 빈 문자열이다. 문서가 속한 작업 폴더의 `compiler/prototype/build/salus`를 먼저 찾고 이어서 `PATH`의 `salus`를 찾는다. 직접 지정할 때는 실행 파일의 절대 경로, 작업 폴더 기준 상대 경로(예: `tools/salus`), 또는 `PATH`에 있는 명령 이름을 쓴다. |

다른 프로젝트나 단독 파일에도 같은 검사기를 쓰려면 사용자 설정의 `salus.lint.compilerPath`에 빌드한 실행 파일의 절대 경로를 넣는다. **문제**에 `lint.compiler` 경고가 뜨면 경로와 실행 권한을 확인한다. 이전 버전의 검사기를 쓰고 있다면 위의 `make` 명령으로 다시 빌드한다. 제한 모드에서는 구문 강조와 스니펫을 사용할 수 있으며, 작업 공간을 신뢰하면 린트가 시작된다. [VS Code의 작업 공간 신뢰 안내](https://code.visualstudio.com/docs/editing/workspaces/workspace-trust)

## 소스에서 패키지 만들기

저장소 루트에서 Node.js 22 이상, npm과 시제품 빌드 도구로 다음 명령을 실행한다.

```sh
cd editors/vscode
npm ci
npm test
npm run package
```

생성되는 파일은 `editors/vscode/salus-0.2.0.vsix`다. 같은 디렉터리에서 데스크톱 실행 파일을 지정하면 임시 VS Code 프로필로 저장 전 수정, 진단 위치, 설정 변경을 검증한다. macOS에서의 예는 다음과 같다.

```sh
npm run test:editor -- "/Applications/Visual Studio Code.app/Contents/MacOS/Code"
```
