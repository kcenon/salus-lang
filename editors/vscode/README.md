# Salus for VS Code

`.sal` 파일을 열면 **Salus** 언어 모드가 적용된다. 함수와 타입, 단위가 붙은 수치, 문자열 보간, 중첩 블록 주석을 구문에 맞춰 표시한다. 줄·블록 주석 전환, 괄호 자동 닫기와 들여쓰기를 지원한다.

새 `.sal` 파일에서 `sal-main`을 입력하고 제안을 선택하면 실행 가능한 예제가 생긴다. `sal-fn`은 인자와 반환 타입을 갖는 함수를 삽입한다. 상태 표시줄에서 현재 언어 모드를 확인할 수 있다.

## 설치

VS Code의 명령 팔레트에서 **Extensions: Install from VSIX...**를 실행한 뒤 `salus-0.1.0.vsix`를 선택한다. 터미널에서는 `code --install-extension salus-0.1.0.vsix`로 설치할 수 있다. [VS Code의 VSIX 설치 안내](https://code.visualstudio.com/docs/configure/extensions/extension-marketplace#_install-from-a-vsix)

## 소스에서 패키지 만들기

저장소 루트에서 Node.js 22 이상과 npm으로 다음 명령을 실행한다.

```sh
cd editors/vscode
npm ci
npm test
npm run package
```

생성되는 파일은 `editors/vscode/salus-0.1.0.vsix`다. 편집기는 시제품과 설계 예제의 문법을 함께 강조한다. 시제품이 지원하는 코드의 타입·단위 검사에는 저장소의 `compiler/prototype/build/salus check` 명령을 사용한다.
