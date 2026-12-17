# Salus 언어 실습

> **언어**: [English](README.md) | **한국어**

저장소 루트에서 프로토타입을 빌드합니다. C++20 컴파일러와 GNU Make가 필요하며, 네이티브 예제에는 `clang++`이 필요합니다.

```sh
make -C compiler/prototype
salus=compiler/prototype/build/salus
```

## 주문별 포장 계획

`plan`은 세 주문을 고정 길이 배열 `[i32; 3]`으로 받습니다. `for order in orders`로 주문을 하나씩 읽고 `var`로 선언한 상자 수와 낱개 수를 갱신합니다. 정수 나눗셈으로 주문마다 채울 수 있는 상자 수를 구합니다. 결과는 이름 있는 구조체 필드로 반환하며, `if` 식으로 처리 상태를 정합니다. [포장 계획 소스](packing_plan.sal)

```sh
"$salus" run examples/language/packing_plan.sal
```

```text
box 1
box 2
box 3
manual: 6 loose
```

크기 4인 상자를 사용합니다. 주문량 10, 6, 2에서 채우는 상자는 각각 2개, 1개, 0개입니다. 각 주문의 낱개 2개를 합산하면 수작업으로 분류할 물건은 6개입니다. 주문을 `[4, 8, 0]`으로 바꾸면 상자 번호는 그대로이고 마지막 줄은 `ready: 0 loose`가 됩니다. `1..=count`에서 `=`를 빼면 상자 3의 라벨이 빠집니다.

## 냉장고 온도 기록

`f64[Cel]`은 섭씨 눈금 위의 절대 눈금 온도(Cel)이고, `f64[K]`는 여기에서 온도 차(K)를 나타냅니다. 절대 눈금 온도에 온도 차를 더해 최종 온도를 얻고, 두 절대 눈금 온도를 빼서 상승폭을 구합니다. `as f64[[degF]]`로 최종 절대 눈금 온도를 화씨로 명시적으로 환산합니다. [온도 기록 소스](cold_storage.sal)

```sh
"$salus" run examples/language/cold_storage.sal
```

```text
end 7 Cel (44.6 [degF])
change 3 K
review true
```

검토 한도와 상승폭이 모두 3 K이므로 `review true`가 출력됩니다. 마지막 호출의 한도를 `4[K]`로 올리면 `review false`가 출력되고, `-1[K]`로 바꾸면 `pre` 계약에서 `E_RUNTIME`이 발생합니다. `start + 3[K]`를 `start + 3[Cel]`로 바꾸면 `check`가 두 절대 눈금 온도를 더하는 식을 `E_UNIT`으로 거부합니다.

## 검사 기록 분류

표준 입력에서 읽은 값을 `Entry::Line`과 `Entry::End`로 구분합니다. `while let`은 읽을 줄이 있는 동안 반복하고, `if let`은 빈 줄을 건너뛰거나 `END`에서 반복을 멈춥니다. `let … else`가 `SCAN` 레코드만 골라내면 `match`가 응답 코드를 분류합니다. `BUSY`가 처음 들어오면 가드가 붙은 분기에서 `retry`를 반환하고, 이후에는 다음 분기에서 `hold`를 반환합니다. [검사 기록 소스](inspection_log.sal)

```sh
printf 'SCAN|PASS\n\nSCAN|BUSY\nSCAN|BUSY\nNOTE|OK\nSCAN|NEW\nEND\nSCAN|OK\n' |
  "$salus" run examples/language/inspection_log.sal
```

```text
accepted
retry
hold
ignored
review
done
```

`PASS`와 `OK`는 같은 분기에서 처리합니다. `NOTE|OK`는 `ignored`, 처음 보는 `SCAN|NEW`는 `review`로 분류합니다. `END` 뒤의 `SCAN|OK`는 읽지 않습니다.

## 다른 실행 엔진에서 결과 확인

`run --engine mir`로도 같은 출력을 얻습니다. 아래 명령은 포장 계획의 네이티브 실행 파일을 임시 디렉터리에 빌드합니다. 마지막 명령은 세 예제의 테스트 6건을 AST·MIR·네이티브 실행 엔진에서 교차 검증합니다.

```sh
"$salus" run --engine mir examples/language/packing_plan.sal
work=$(mktemp -d)
"$salus" build -o "$work/packing_plan" examples/language/packing_plan.sal
"$work/packing_plan"
"$salus" test --engines=both examples/language
```

함수 계약, 모듈, 소유권과 병행 작업의 개별 실행 예제는 [프로토타입 사용법](../../docs/usage.ko.md)에서 찾아볼 수 있습니다. 튜플, 옵셔널(`T?`), 범위 타입, 코드 체계, 클로저와 파이프처럼 이 실습 뒤에 추가된 문법은 [사용자 안내서](../../docs/guide/README.ko.md)의 예제로 익힐 수 있습니다.
