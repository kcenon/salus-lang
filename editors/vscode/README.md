# Salus for VS Code

`.sal` 파일을 열면 **Salus** 언어 모드가 적용된다. 함수와 타입, 단위가 붙은 수치, 문자열 보간, 중첩 블록 주석을 구문에 맞춰 표시한다. 줄·블록 주석 전환, 괄호 자동 닫기와 들여쓰기를 지원한다.

새 `.sal` 파일에서 `sal-main`을 입력하고 제안을 선택하면 실행 가능한 예제가 생긴다. `sal-fn`은 인자와 반환 타입을 갖는 함수를 삽입한다. 상태 표시줄에서 현재 언어 모드를 확인할 수 있다.

## 설치

VS Code의 **Extensions: Install from VSIX...** 명령에서 사용하는 운영체제와 CPU에 맞는 VSIX를 선택한다. Apple Silicon Mac에서는 터미널에서도 아래처럼 설치할 수 있다. 패키지에는 Salus 인터프리터, 컴파일러와 네이티브 런타임이 들어 있다. [VS Code의 VSIX 설치 안내](https://code.visualstudio.com/docs/configure/extensions/extension-marketplace#_install-from-a-vsix)

```sh
code --install-extension editors/vscode/salus-darwin-arm64-0.19.0.vsix
```

## 편집기에서 실행하고 빌드하기

1. 신뢰한 폴더에 `hello.sal`을 만들고 `sal-main` 스니펫을 삽입한다. 저장소에서는 `examples/prototype.sal`을 바로 열어도 된다.
2. 편집기 오른쪽 위 **▶ 현재 파일 실행**을 누른다. **실행 → 디버깅 없이 실행**(**Ctrl+F5**)도 사용할 수 있다. 편집 내용이 저장되고 통합 터미널에 결과가 나온다. 표준 입력을 읽는 프로그램에는 같은 터미널에서 값을 입력하고 Enter를 누른다. 기본값은 AST 인터프리터다. 설정의 `salus.run.engine`에서 `mir`를 선택하면 MIR 인터프리터로, `native`를 선택하면 컴파일한 프로그램으로 실행한다.
3. 같은 파일을 다른 방식으로 한 번 실행하려면 편집기 **… → 실행 방식 선택 후 실행**에서 **AST 인터프리터**, **MIR 인터프리터**, **네이티브 빌드 후 실행** 중 하나를 선택한다. 다음번 **▶** 실행에는 설정의 기본값이 적용된다.
4. **네이티브 빌드**를 누르면 소스 폴더 아래 `.salus-build/`에 실행 파일이 생긴다. 파일만 연 창에서도 이 위치는 같다. `hello.sal`의 결과는 `.salus-build/hello`다. 빌드와 실행을 한 번에 하려면 편집기 **…** 메뉴나 명령 팔레트의 **Salus: 네이티브 빌드 후 실행**을 선택한다. 빌드가 성공한 뒤 새 프로그램을 시작한다.

두 실행 방식의 결과를 비교하려면 저장소에서 `examples/logic.sal`을 열고 **▶ 현재 파일 실행**을 누른 다음 **… → 실행 방식 선택 후 실행 → 네이티브 빌드 후 실행**을 선택한다. 두 터미널 모두 `false`, `true`, `false`를 한 줄씩 출력한다. 첫 호출에서는 그룹 수가 0이어서 오른쪽의 나눗셈을 건너뛴다.

함수 하나를 시험하려면 **Salus: 대화형 인터프리터 열기 (REPL)**를 선택한다. 현재 `.sal` 파일을 저장한 뒤 모듈을 불러온다. `examples/prototype.sal`에서 `total(250[mg], 750[mg])`를 입력하면 `1 g`가 나온다. `let`으로 값을 보관하고 `:type 식`, `:own 이름`으로 확인한다. 다른 언어 파일이나 빈 창에서 명령 팔레트로 열면 빈 세션을 시작한다. `:help`로 명령을 확인하고 `:quit`로 끝낸다.

린트와 두 인터프리터, MIR 디버거는 VSIX에 포함된 실행 파일로 동작한다. 네이티브 빌드에는 확장 호스트의 `PATH`에 LLVM 16 이상을 지원하는 `clang++`가 필요하다. macOS에서는 Xcode Command Line Tools에서 제공한다. 다른 Clang을 쓰려면 설정의 `salus.native.clangPath`에 실행 파일 경로를 입력한다. 원격 작업 공간에서는 해당 호스트의 운영체제와 CPU에 맞는 확장을 설치한다. 컴파일 오류의 위치는 **문제** 패널에서, 링커 출력과 종료 코드는 **터미널**에서 확인한다.

### 프로젝트의 시작 파일과 실행 방식 지정하기

1. 폴더로 연 프로젝트에서 `examples/prototype.sal`을 열고 편집기 **… → 프로젝트 실행 구성에 추가**를 선택한다.
2. **AST 인터프리터**, **MIR 인터프리터**, **네이티브 빌드 후 실행** 중 하나를 고른다. 확장이 소스가 속한 폴더의 `.vscode/launch.json`에 시작 파일과 실행 방식을 기록한다. 이 문서에 저장 전 편집이 있으면 추가된 내용과 함께 확인한 뒤 저장한다.
3. **실행 및 디버그**의 목록에서 추가한 구성을 선택한다. 다른 소스를 연 상태에서도 **Ctrl+F5**는 지정한 프로그램을 실행하고 **F5**는 그 프로그램의 MIR 디버거를 연다. 네이티브를 골랐다면 Ctrl+F5로 빌드한 결과에서 `1 g`, `0 mm`, `accepted`를 확인할 수 있다.

같은 파일에 여러 실행 방식을 등록할 수 있다. 같은 구성을 다시 고르면 항목 하나를 유지한다. 이미 같은 이름에 다른 내용이 있으면 확장이 충돌을 알려 준다. 직접 작성할 때는 다음과 같이 시작 파일과 방식을 지정한다.

```json
{
  "version": "0.2.0",
  "configurations": [
    {
      "name": "Salus 예제",
      "type": "salus",
      "request": "launch",
      "program": "${workspaceFolder}/examples/prototype.sal",
      "runMode": "native"
    }
  ]
}
```

**실행 및 디버그** 목록에서 **Salus 예제**를 선택하고 **Ctrl+F5**를 누르면 어느 파일을 편집하고 있든 이 예제를 빌드해 실행한다. 터미널에는 `1 g`, `0 mm`, `accepted`가 차례로 표시된다. 빌드 오류나 취소가 발생하면 실행 단계도 중단된다. 같은 구성에서 **F5**를 누르면 MIR 디버거로 예제의 중단점에 멈춘다. `runMode`에는 `ast`, `mir`, `native`를 쓸 수 있고, 생략하면 `salus.run.engine`을 따른다. 현재 편집한 파일을 실행하는 구성에는 `"program": "${file}"`을 사용한다. [VS Code 실행 구성](https://code.visualstudio.com/docs/debugtest/debugging-configuration)

## 테스트 탐색기에서 실행하기

1. `examples/logic.sal`을 열고 왼쪽 활동 표시줄의 **테스트**를 선택한다. `zero_groups_skip_division` 옆 ▶를 누르면 해당 테스트 하나가, 파일 옆 ▶를 누르면 두 테스트가 실행된다. 폴더 창에서 **모든 테스트 실행**을 누르면 아직 열지 않은 `.sal` 파일도 검색한다.
2. 기본 프로필은 AST 인터프리터다. 테스트의 컨텍스트 메뉴에서 **프로필을 사용하여 테스트 실행**을 열고 **인터프리터와 네이티브 비교**를 선택하면 AST·MIR·네이티브의 결과를 대조한다. 네이티브 실행에는 `clang++` 또는 `salus.native.clangPath`에 지정한 링커가 필요하다. [VS Code 테스트 탐색기](https://code.visualstudio.com/docs/debugtest/testing)
3. 두 번째 테스트의 `assert(!enough_per_group(5))`를 `assert(enough_per_group(5))`로 바꾸고 다시 실행한다. 실패 항목의 메시지를 누르면 단언이 있는 줄로 이동한다. `!`를 복구해 다시 실행하면 통과한다.

새 테스트는 `sal-test` 스니펫으로 작성한다. 테스트만 든 파일도 열고 실행할 수 있다. 편집할 때 탐색기가 테스트 목록을 갱신하며, 실행할 때 해당 파일을 저장한다. 폴더 없이 파일만 연 창에서는 편집기 **… → 현재 파일 테스트**로 시작할 수 있다. 이 명령은 `salus.test.engines` 설정(`ast`, `mir`, `native`, `both`)을 따른다. 입력이 있는 테스트는 `salus.test.inputFile`에 파일 경로를 지정한다. 각 테스트와 각 실행기가 처음부터 같은 바이트를 읽는다.

### 요구사항별로 테스트하기

1. `examples/traceability.sal`을 열고 편집기 **… → 현재 파일 요구사항 추적**을 선택한다. 터미널에서 `RC-CAPACITY` 아래에 구현 함수 `accepts_count`와 테스트 두 개의 위치가 나온다. 누락이나 ID 충돌이 있으면 **문제** 패널에서 해당 선언으로 이동할 수 있다.
2. **… → ID로 테스트 실행**을 선택한다. `REQ-BATCH-SIZE`를 고르면 양 끝값을 확인하는 테스트 한 개가, `RC-CAPACITY`를 고르면 범위 밖을 확인하는 테스트까지 두 개가 실행된다. 실행기는 `salus.test.engines` 설정을 따른다. `both`를 고르면 AST·MIR·네이티브 결과를 비교한다.
3. 여러 파일에 걸친 테스트는 **테스트** 보기에서 찾아본다. 각 함수 옆에 연결된 ID가 표시된다. 필터 입력란에 `@`를 입력해 Salus의 해당 ID 태그를 선택할 수 있다. 폴더 전체의 구현과 외부 요구사항 목록을 대조하려면 CLI에서 `salus trace --requirements requirements.txt src/`를 실행한다. 목록은 한 줄에 요구사항 ID 하나씩 적는다. [VS Code 테스트 태그](https://code.visualstudio.com/api/extension-guides/testing#test-tags)

## 중단점에서 값 확인하기

1. `examples/prototype.sal`을 열고 9행의 `let mass = total(...)` 왼쪽 여백을 눌러 중단점을 설정한다. **F5** 또는 편집기 **… → 현재 파일 디버그**로 시작한다. 파일 하나만 연 창에서도 사용할 수 있다.
2. 9행에서 **F11**을 누르면 `total` 함수로 들어간다. **실행 및 디버그 → 변수**에서 `first = 250 mg`와 `second = 750 mg`를 확인하고 **호출 스택**에서 `main`을 선택하면 호출한 위치를 볼 수 있다.
3. **Shift+F11**로 호출자에게 돌아오면 변수 창에 `mass = 1 g`이 보인다. **F10**은 다음 문장으로, **F5**는 다음 중단점까지 진행한다. **Shift+F5**로 종료한다.

디버거는 MIR 인터프리터를 사용한다. 프로그램의 출력과 키보드 입력은 **Salus 디버그** 터미널에 표시된다. 변수와 감시 창에서는 지역 변수 이름을 조회할 수 있다. 일반 문자열과 `Phi`·`PatientId`의 값은 `<masked>`로 표시한다. `launch.json`에서 `type`을 `salus`, `request`를 `launch`, `program`을 `${file}`로 지정할 수 있다. `stopOnEntry`를 `true`로 설정하면 첫 실행 문장에서 멈춘다. [VS Code 디버거 사용법](https://code.visualstudio.com/docs/debugtest/debugging)

### 특정 값이나 적중 횟수에서 멈추기

1. `examples/branches.sal`의 4행(`if n > 0`) 왼쪽 여백을 오른쪽 클릭해 **조건부 중단점 추가**를 선택한다. **표현식**에 `n == 0`을 입력하고 **F5**를 누르면 두 번째 `sign` 호출에서 멈춘다. **변수** 창의 `n`은 `0`이다.
2. 같은 중단점을 **중단점 편집 → 적중 횟수**로 바꿔 `2`를 입력하고 다시 시작하면 두 번째 방문에서 멈춘다. `N` 또는 `==N`은 N번째, `>=N`은 N번째부터 매번, `%N`은 N번마다 멈춘다. N은 1부터 2,147,483,647까지다.
3. 단위가 있는 값을 비교할 때는 Salus의 단위 규칙을 따른다. `examples/prototype.sal` 5행에서 `(first + second) as f64[g] == 1[g]`을 사용하면 두 인수의 합이 1그램일 때 멈춘다.

조건식은 현재 문장을 실행하기 직전의 `bool`, `i32`, `f64` 지역 변수와 리터럴을 사용한다. 괄호, 산술, 비교, 부정과 수치 타입 변환을 쓸 수 있다. 확장 0.16.0에 포함된 처리계에서는 여러 조건을 `&&`와 `||`로 묶을 수 있다. 예를 들어 `n != 0 && 8 / n >= 2`는 `n`이 0일 때 나눗셈을 건너뛴다. 결과 타입은 `bool`이어야 한다. 문자열, 보호 식별자, 함수 호출과 단위 오류는 중단점 설명에서 거부 사유를 확인할 수 있다. 실행 중 0 나누기처럼 계산이 실패하면 디버그 콘솔에 한 번 알리고 다음 방문에서 조건을 다시 평가한다.

횟수는 세션의 모든 태스크에 걸쳐 중단점별로 센다. 한 호출이 같은 줄의 다음 문장으로 진행하면 한 번으로 센다. 조건과 횟수를 함께 쓰면 조건이 참인 방문만 센다. CLI에서 같은 예제에 `b 4 hit 1 if n == 0`을 입력하면 0이 들어온 첫 호출에 멈춘다. 규칙을 바꾸거나 삭제 후 다시 추가하면 그 중단점의 횟수가 초기화된다. 설정으로 실행 파일을 따로 지정한 경우 조건 중단점에는 확장 0.6.0과 함께 배포한 버전 이상이 필요하다. [VS Code 조건부 중단점](https://code.visualstudio.com/docs/debugtest/debugging#_conditional-breakpoints)

### 공유 값이 바뀐 줄에서 멈추기

1. `examples/lost_update.sal`의 12행 `task::scope`에 줄 중단점을 놓고 **F5**를 누른다. 이 시점에는 `cell`의 초기화가 끝났다.
2. **실행 및 디버그 → 변수**에서 `cell`을 우클릭해 **Break on Value Change**를 선택한다. **중단점** 목록에 `cell (AtomicI32)`가 나타난다.
3. **F5**를 누르면 자식 태스크가 5행의 `store`를 실행한 직후에 멈춘다. 중단 사유에 `0 → 1`이 표시되고 호출 스택에는 `increment`와 `update`가 보인다. 기본 스케줄에서 **F5**를 한 번 더 누르면 다른 태스크가 같은 줄에서 `1 → 2`로 바꾸는 순간을 볼 수 있다.

감시는 선택한 셀을 따라간다. 다른 이름으로 복사하거나 다른 함수·태스크에 넘긴 셀도 추적한다. 읽기와 같은 값 쓰기는 계속 실행한다. 중단점 목록에서 감시를 끄거나 삭제할 수 있고, 새 실행에서는 변수를 다시 선택한다. [VS Code 데이터 중단점](https://code.visualstudio.com/docs/debugtest/debugging#_data-breakpoints)

### 런타임 패닉이 발생한 위치에서 멈추기

다음 내용을 `divide.sal`로 저장한다.

```salus
module demo;
fn divide(value: i32, divisor: i32) -> i32 {
    value / divisor
}
fn main() { io::println(divide(7, 0)); }
```

1. 처음 실행할 때는 마지막 줄에 **F9**로 중단점을 두고 **F5**를 누른다. **실행 및 디버그 → 중단점**에서 **런타임 패닉**을 선택한다. 이 항목은 기본으로 꺼져 있다.
2. **F5**를 다시 누르면 3행의 `/`에서 멈춘다. **변수**에서 `value = 7`과 `divisor = 0`을 확인한다. **호출 스택**에서 `main`을 선택하면 0을 넘긴 줄로 이동한다.
3. **F5**로 계속하면 프로그램이 정리 작업을 수행하고 디버그 터미널에 `[E_RUNTIME] i32 division by zero`와 종료 코드 1이 표시된다. 다음부터는 선택한 패닉 중단점만으로 같은 오류를 잡을 수 있다.

계약 위반, 단언 실패, 배열 범위 오류와 교착 상태도 원인이 된 연산에서 멈춘다. 해제 도중 두 번째 패닉이 나면 해당 소멸자에서도 멈춘다. 중단 시점의 문자열과 보호 식별자는 변수 창에서 `<masked>`로 보인다. 실행 파일 경로를 직접 설정했다면 확장 0.7.0과 함께 배포한 버전 이상이 필요하다. [VS Code 중단점과 변수 검사](https://code.visualstudio.com/docs/debugtest/debugging#_breakpoints)

### 태스크 실행 순서에 따라 달라지는 오류 찾기

1. 저장소의 `examples/lost_update.sal`을 연다. 두 태스크가 같은 셀에 각각 1을 더한다. 기본 순서로 실행하면 `count == 2` 단언을 통과한다.
2. 편집기 **… → 태스크 스케줄 탐색**을 선택한다. 서로 다른 순서로 MIR 프로그램을 실행한 뒤 목록에 반환값과 패닉 위치를 표시한다. 제목에서 실제 실행 횟수와 탐색 종료 사유를 확인할 수 있다.
3. **런타임 패닉** 항목을 선택하면 그 순서로 디버거가 다시 실행된다. `assert(count == 2)`에서 지역 변수 `count`는 `1`이다. 두 태스크가 모두 0을 읽고 각각 1을 저장한 결과다. 반환값 항목을 선택하면 그 결과를 내는 순서로 첫 문장에서 멈춘다.

설정 `salus.explore.depth`는 실행당 다른 선택을 시도할 분기점 수(기본 8), `salus.explore.maxSchedules`는 실행 횟수(기본 256)다. 제목에 상한이 표시되면 탐색하지 않은 순서가 있다. 탐색 중에는 알림에서 취소할 수 있다. 입력이 필요하면 `salus.explore.inputFile`에 파일 경로를 지정한다. 모든 탐색 실행은 같은 파일 내용의 처음부터 읽는다. 기본 입력은 비어 있다.

### 탐색한 결과를 저장하고 다시 열기

1. 탐색 결과가 열려 있으면 **이 목록에서 재현 구성 저장…**을 눌러 보관할 패닉이나 반환값을 고른다. 편집기 **… → 스케줄 재현 구성 저장**으로 탐색과 저장을 바로 시작할 수도 있다. 확장은 현재 VS Code 프로필에 파일 위치, 태스크 선택 경로, 결과 종류와 소스·입력의 식별값을 저장한다. 입력 파일을 사용했다면 그 파일도 원래 위치에 보관한다.
2. 나중에 같은 소스를 열고 **… → 저장한 스케줄 재현**에서 항목을 선택한다. 창을 다시 열거나 탐색 한도를 바꾼 뒤에도 저장한 경로를 바로 디버그할 수 있다. 필요가 없어진 구성은 목록의 **저장 항목 삭제…**에서 지운다.
3. 폴더 창에서 같은 스케줄을 **F5**로 반복하려면 **… → 프로젝트 실행 구성에 추가**에서 저장한 패닉이나 반환값을 고른다. **실행 및 디버그** 목록에서 그 이름을 선택한다. 창을 다시 열거나 다른 실행 구성을 편집한 뒤에도 이 프로젝트 항목으로 같은 경로를 재현할 수 있다. 실행 구성에는 소스·입력 파일 경로, 스케줄과 식별값이 들어간다. **Ctrl+F5**는 `salus.run.engine` 또는 구성의 `runMode`를 따른다. 파일 하나만 연 창에서는 **저장한 스케줄 재현**으로 다시 시작한다.

0.9.0 실행기는 탐색에서 실제로 읽은 소스와 입력 바이트로 식별값을 만든다. 공백이나 줄바꿈만 바꾸어도, 저장했던 입력 파일의 내용을 바꾸어도 재현 실행은 종료 코드 2로 중단된다. 터미널에서 소스와 입력 중 어느 쪽이 달라졌는지 확인할 수 있다. 변경된 프로그램을 검토하려면 다시 탐색해서 새 결과를 저장한다. 네이티브는 빌드 시 소스를 검사하고 실행 시 입력을 검사한다.

팀에서 `launch.json`을 공유한다면 다음처럼 태스크 경로와 식별값을 함께 넣는다. 예제의 식별값은 저장소의 `examples/lost_update.sal`과 빈 입력에 해당한다. 다른 파일은 `salus run --engine mir --explore-schedules --fingerprint FILE`의 보고서에서 `fingerprint`를 얻는다. 입력 파일이 있으면 탐색에 `--input FILE`을 추가하고 실행 구성의 `scheduleInput`에 그 경로를 지정한다. 상대 경로는 작업 폴더 기준이며 단일 파일 창에서는 소스 폴더 기준이다.

```json
{
  "type": "salus",
  "request": "launch",
  "name": "갱신 누락 재현",
  "program": "${workspaceFolder}/examples/lost_update.sal",
  "schedulePath": "v1.0/2.0/3.0/3.1/2.1/2.2/2.2/2",
  "scheduleFingerprint": "v1.f20bfd31bba51f42ef7dba60cf26c49be87e655e1e1e00405c703e92dcfbfc2d.1f322594f6ec01278576b707dd33d41284c1bc31b235d64a122f1310360ea4c9",
  "stopOnPanic": true
}
```

### 디버깅 중 함수 본문 바꾸기

일반 **F5** 세션에서 `.sal` 파일의 함수 본문을 수정한 뒤 명령 팔레트에서 **Salus: 수정한 함수 본문 적용**을 실행한다. 이 명령은 디버깅을 시작한 원본을 저장하고 검사한다. 중단점에 있으면 그 자리에서 적용하고, 프로그램이 실행 중이면 다음 문장이나 패닉 지점에서 적용한다. 터미널 입력을 기다리는 프로그램에는 입력을 주면 된다.

이미 시작한 호출은 원래 본문과 지역 변수를 유지한다. 새 호출부터 수정한 코드를 사용한다. 호출 스택에서 **리비전 1**처럼 번호가 붙은 프레임을 열면 당시 소스를 볼 수 있다. 원본 파일의 중단점은 새 리비전의 실행 가능한 줄과 조건으로 다시 검사하고 적중 횟수를 새로 센다.

- 매번 저장할 때 적용하려면 설정에서 **Salus › Debug: Reload On Save**를 켠다. 기본 설정에서는 명령을 실행한 시점에 적용한다.
- 검사 오류는 편집한 파일에서 고치고 다시 적용한다. 모듈 선언, 함수 시그니처·계약 또는 구조체 필드가 바뀌면 세션을 재시작한다. 본문을 수정한 비동기 함수에 대기 중인 호출이 있으면 그 호출이 끝난 뒤 다시 적용한다.
- 디버깅을 기록하려면 `launch.json`의 해당 구성에 `"recordFile": "${workspaceFolder}/trial.salrec"`을 추가한다. 새 파일 이름을 사용한다. `salus replay trial.salrec --info`는 본문을 교체한 태스크·소스 리비전·행·열을 보여 준다. 변경한 세션과 중간에 끝낸 세션은 결정적 재생에서 제외한다.

### 실제 실행을 기록하고 다시 디버그하기

1. 신뢰한 VS Code 창에서 `.sal` 파일을 연다. **… → Salus: 실행 기록 저장**을 누르고 새 `.salrec` 파일 이름을 정한다.
2. **터미널 입력** 또는 **입력 파일 사용**을 선택하면 소비한 입력의 길이와 해시를 암호화해 저장한다. **합성 테스트 입력 포함**을 선택하면 소비한 입력도 암호화해 보관한다. 프로그램의 출력과 패닉은 작업 터미널에 표시된다.
3. 같은 소스를 연 상태에서 **… → Salus: 실행 기록으로 디버그**를 누르고 기록을 선택한다. 필요한 경우 원래 입력 파일을 선택하는 창이 열린다. 첫 문장에서 **F5**를 눌러 중단점까지 계속하고, **F10**으로 한 줄씩 실행하거나 **변수**에서 값을 확인한다.

자주 여는 기록은 `.vscode/launch.json`의 `configurations` 배열에 추가한다. **F5**는 MIR 디버거를 열고 **Ctrl+F5**는 기록 당시의 인터프리터로 재생한다. `runMode`에 `ast`나 `mir`를 지정하면 Ctrl+F5의 엔진을 선택할 수 있다.

```json
{
  "type": "salus",
  "request": "launch",
  "name": "타임아웃 기록 재생",
  "program": "${workspaceFolder}/examples/timeout.sal",
  "replayFile": "${workspaceFolder}/timeout.salrec",
  "stopOnEntry": true,
  "stopOnPanic": true
}
```

입력 원문을 포함하지 않았고 프로그램이 실제로 읽은 바이트가 있으면 `replayInput`에 입력 파일을 지정한다. 기록은 AST·MIR에서 지원한다. 일반 실행 설정이 `native`이면 **실행 기록 저장**은 MIR로 실행하고 터미널 제목에 엔진을 표시한다. 원격 창에서는 원격 확장 호스트의 키와 파일을 사용한다. 키는 `$XDG_STATE_HOME/salus/record.key` 또는 `~/.local/state/salus/record.key`에 있다. CLI에서는 `salus replay timeout.salrec --debug`로 연다.

## 정의와 타입 찾아보기

신뢰한 창에서 `examples/prototype.sal`을 열고 `main` 안의 `total` 호출에 커서를 둔다. **F12**를 누르면 함수 선언으로 이동한다. **Shift+F12**로 같은 선언의 참조를 볼 수 있다. `mass`에 마우스를 올리면 추론된 타입 `f64[g]`가 표시된다. 탐색기의 **개요(Outline)**에는 함수, 구조체, 필드, 소멸자가 나타난다.

언어 서버는 현재 편집 중인 단일 모듈을 분석한다. 저장 전 변경, 안쪽 블록에 가려진 이름, 계약의 결과 바인딩과 태스크 범위도 구별한다. 구조체의 축약 초기화 `Dose { mg }`에서 `mg`의 정의를 찾으면 지역 변수와 구조체 필드 두 위치를 선택할 수 있다. 호버는 선언과 타입을 표시하며 프로그램을 실행하지 않는다.

다른 LSP 편집기에서도 설치된 확장의 `src/language-server.cjs`를 `node 경로/src/language-server.cjs --stdio`로 실행할 수 있다. 초기화 옵션 `compilerPath`에 Salus 0.11 이상의 실행 파일을 지정하거나 `salus`를 `PATH`에 둔다. 서버는 열린 문서의 UTF-16 위치를 사용한다. [Language Server Protocol 3.17](https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/)

## Salus 문서 서식 지정

신뢰한 창에서 `.sal` 파일을 열고 명령 팔레트의 **문서 서식 지정(Format Document)**을 실행한다. macOS 기본 단축키는 **⇧⌥F**다. 상태 표시줄의 들여쓰기 설정에 따라 탭이나 공백을 사용한다. 함수·구조체 본문, 문장, 연산자 주변 공백을 정리하고, 주석·문자열 보간·단위 표기의 내용은 보존한다. 편집 중 구문 오류가 있으면 먼저 문제 패널에서 해당 위치를 확인한다. [VS Code 서식 지정](https://code.visualstudio.com/docs/editing/codebasics#_formatting)

Salus 파일을 저장할 때마다 적용하려면 작업 폴더의 `.vscode/settings.json`에 다음 설정을 넣는다.

```json
{
  "[salus]": {
    "editor.defaultFormatter": "salus-lang.salus",
    "editor.formatOnSave": true
  }
}
```

스케줄 재현 구성은 소스의 정확한 바이트를 기록한다. 서식 변경을 저장한 뒤 새 소스로 디버깅하려면 스케줄을 다시 탐색해 저장한다.

## 편집 중 오류 확인하기

1. 신뢰한 작업 공간에서 `tests/prototype/cases/unit.sal`을 연다. 5행의 `mass + elapsed`에서 `+`에 밑줄이 생긴다. 마우스를 올리거나 **보기 → 문제**를 열면 질량과 시간을 더할 수 없다는 설명과 `E_UNIT` 코드가 보인다.
2. `+`를 `/`로 바꾸고 잠시 기다리면 저장 전에도 진단이 사라진다. 예제를 원래대로 두려면 실행 취소한다.
3. 명령 팔레트의 **Salus: 현재 파일 검사**로 즉시 다시 검사할 수 있다. 파일을 열거나 저장할 때도 검사한다.

린트는 현재 문서의 텍스트를 로컬 컴파일러의 `check`에 전달한다. 시제품이 지원하는 문법, 이름, 타입, 단위, 좌표계와 환자 식별자 보호 규칙을 검사하고 첫 오류의 위치와 설명을 표시한다. 설계 예제에는 시제품이 아직 지원하지 않는 문법이 있어 `E_SYNTAX`가 표시될 수 있다. 정수 오버플로 같은 실행 시점의 결과는 `salus run`으로 확인한다.

### 도구 설정

| VS Code 설정 | 동작 |
|---|---|
| `salus.run.engine` | **현재 파일 실행** 및 **디버깅 없이 실행**의 기본 방식을 `ast`, `mir`, `native` 중에서 선택한다. |
| `salus.native.clangPath` | 네이티브 링크에 쓸 `clang++`를 지정한다. 비우면 `SALUS_CLANGXX` 환경 변수와 `PATH` 순으로 찾는다. |
| `salus.compilerPath` | 검사·실행·디버깅·빌드에 쓸 실행 파일을 지정한다. 절대 경로, 작업 폴더 기준 상대 경로 또는 `PATH`에 있는 명령 이름을 쓸 수 있다. |
| `salus.lint.compilerPath` | 이전 버전의 설정이다. `salus.compilerPath`가 비어 있으면 기존 값을 사용한다. |
| `salus.lint.enabled` | 기본값은 `true`다. 끄면 편집 중 자동 검사와 진단 표시가 멈춘다. 실행·빌드 명령은 계속 쓸 수 있다. |
| `salus.lint.requireMain` | 기본값은 `true`다. 진입점이 없는 라이브러리 폴더에서는 `false`로 설정한다. 함수 본문의 타입·단위·소유권 검사는 계속 적용된다. |

경로를 따로 지정하지 않으면 문서가 속한 작업 폴더의 `compiler/prototype/build/salus`, 확장에 포함된 도구, `PATH`의 `salus` 순서로 찾는다. 시제품을 직접 개발하는 경우에는 저장소 루트에서 `make -C compiler/prototype`으로 작업 폴더의 실행 파일을 갱신한다. 제한 모드에서는 구문 강조와 스니펫을 쓸 수 있고 작업 공간을 신뢰하면 린트·실행·빌드가 활성화된다. [VS Code 작업 공간 신뢰](https://code.visualstudio.com/docs/editing/workspaces/workspace-trust)

## 소스에서 패키지 만들기

저장소 루트에서 Node.js 22 이상, npm과 시제품 빌드 도구로 다음 명령을 실행한다.

```sh
cd editors/vscode
npm ci
npm test
npm run package
```

패키지 명령은 현재 호스트에서 시제품을 새로 빌드하여 `salus-<플랫폼>-0.19.0.vsix`를 생성한다. 아래 명령은 임시 프로필에서 서식 지정과 코드 탐색, 린트, 테스트 탐색기, 두 인터프리터, REPL, 네이티브 빌드, 핫 리로드와 데이터 중단점을 시험한다. 요구사항 추적 명령은 실제 터미널에서 실행하고, ID 선택으로 연결된 테스트만 실행되는지 확인한다. 프로젝트 실행 구성은 실제 파일에 저장하고 창을 다시 연 뒤, 다른 구성을 추가한 상태에서 F5로 같은 스케줄에 멈추는지 확인한다. 암호화된 실행 기록도 다시 열어 중단점에서 재생한다. [플랫폼별 VSIX](https://code.visualstudio.com/api/working-with-extensions/publishing-extension#platformspecific-extensions)

```sh
npm run test:editor -- "/Applications/Visual Studio Code.app/Contents/MacOS/Code"
```
