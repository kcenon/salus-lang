# M1 단위 환산 오라클과 시제품 대조

> **언어**: [English](m1-unit-oracle.md) | **한국어**

G2에서는 두 실행 엔진이 같은 환산 오류를 내는 경우까지 찾기 위해 독립적으로 계산한 기대값을 쓴다. 리허설은 기본 모드에서 C++ 시제품의 `check`와 AST 실행기를, `--engines both`에서 같은 소스의 공통 검사와 MIR·네이티브 결과를 검증한다. 아래 사례와 기대값을 구현 전에 정했다. G2의 최소 건수와 하위 구성은 `kcenon`이 2026-11-24에 채택했다. 정식 오라클과 관측 판은 별도 사전 검토와 동결을 거친다. [검증 전략](../08-roadmap.ko.md#86-검증-전략)

## 기대값의 출처

기준은 UCUM 2.2의 대소문자를 구분하는 정의다. 원본 `ucum-essence.xml`의 SHA-256은 `dfccea1b5dc284245ebae97edd1dc03c45864da4e87df55bc9851797b4fd0b61`이다. 질량·시간·길이는 g·s·m을 기준으로 두고, 접두어의 10진 배율을 적용한다. 분은 60초, 시간은 60분, L는 세제곱 데시미터, %는 1/100으로 전개한다. 오라클은 이 관계를 유리수로 계산하며 실행할 때 네트워크나 컴파일러의 환산표를 읽을 필요가 없다. [고정한 UCUM 정의 파일](https://github.com/ucum-org/ucum/blob/d060c6d3dfe3b0deb196c190b8024d95385e0b92/ucum-essence.xml) · [UCUM 명세](https://ucum.org/ucum)

첫 리허설에서 허용한 원자 기호는 `1 % ug mg g kg ms s min h mm cm m mL L`이다. 곱셈 `.`과 나눗셈 `/`을 왼쪽부터 적용하고, 맨 앞의 `/`는 역수로 읽는다. 부피는 길이의 세제곱으로 계산한다. 집합 밖의 기호나 지원하지 않는 문법은 입력 오류로 처리한다.

## UCUM 지원 단위 사전 생성

M1의 별도 생성기는 고정 원본 XML의 SHA-256과 판을 확인한 뒤 대소문자를 구분하는 M1 기준 부분집합 19개 표기의 수치 사전을 JSON으로 낸다. 이 가운데 `1`은 무차원 항등원이다. 나머지는 XML에서 기본 단위, 파생 단위와 접두어를 구해 해석한다. 예를 들어 `mL`은 접두어 `m`과 `L → l → dm3`의 정의를, `%`는 `10*-2`를 읽어 계산한다. `Cel`과 `[degF]`의 배율은 XML의 함수 인수에서, 역함수 상수는 UCUM 본문 §§30·43에서 가져온다. 생성기는 오라클이나 처리계를 호출하지 않고, 어느 쪽도 이 생성물을 입력으로 쓰지 않는다. [생성기](../../review/m1-units/generate_dictionary.py) · [원문 대조](#p1a-전-ucum-원문-대조)

스키마 1의 `source`는 버전·개정 날짜·커밋·XML SHA-256·출처·이용 조건 링크다. `dimension_order` 및 `base_units`는 질량·시간·길이·온도와 g·s·m·K의 순서를 정한다. 각 `units` 항목에 `code`, 네 정수 지수 `dimension`, 변환 `transform`이 있다. 기약분수는 JSON 정수 쌍 `[분자, 분모]`다. `linear`는 입력에 `scale`을 곱해 기준 단위로 바꾸고, `affine`은 그 뒤 `offset`을 더한다. 이 사전은 지원하는 표기와 해당 정의의 전개에 한한다. 아핀 함수는 고정판의 `cel(1 K)`와 `degf(5 K/9)`만 다룬다.

공식 원본 XML을 확보한 뒤 네트워크 없이 생성할 수 있다. 표준 출력에는 사전만 쓰며 바이트·판이 다르면 종료 코드 2와 오류를 낸다. 오프라인 회귀는 다른 배율을 가진 자체 합성 XML로 19개 지수·배율, 두 온도점의 오프셋, 반복 출력과 입력 거부를 대조한다.

```sh
ucum_work=$(mktemp -d)
curl -fsSL https://raw.githubusercontent.com/ucum-org/ucum/d060c6d3dfe3b0deb196c190b8024d95385e0b92/ucum-essence.xml \
  -o "$ucum_work/ucum-essence.xml"
python3 -IB review/m1-units/generate_dictionary.py "$ucum_work/ucum-essence.xml" > "$ucum_work/salus-units.json"
python3 -IB -m unittest discover -s tests/m1 -p test_ucum_dictionary.py
```

2026-11-24 기준판 `ab6d948` 위에서 테스트를 먼저 작성했다. 빈 임시 생성기에서는 실패 3건과 빈 출력의 JSON 해석 오류 3건이 발생했고 구현 이후 6/6이 통과했다. 실제 고정 XML의 결과 19개를 별도로 계산한 기약분수·차원·변환 종류와 모두 대조했다. 두 번 생성한 JSON의 SHA-256은 `d2b27e1256b7aaa19e23cf46d6bf08d50fb135a9459b6e6bb97f2a224337d854`로 일치했다. [오프라인 회귀](../../tests/m1/test_ucum_dictionary.py)

고정 릴리스의 이용 조건은 원본을 변경하거나 파생 저작물을 만드는 행위를 제한하고, 원문 전체를 재배포할 경우 저작권·이용 조건·보증 면책 고지를 요구한다. 이 절차는 변경 없는 원본을 로컬에서 읽고 Salus의 지원 범위와 계산값만 출력한다. 저장소에는 생성기와 합성 시험만 두며 원본 XML과 생성된 사전은 로컬 산출물로 관리한다. 배포에 포함하려면 포함할 자료와 권한을 별도로 확인한다. DICOM·HL7 사전 생성기와 나머지 M1 산출물은 별도다. [고정 릴리스 이용 조건 §§1.3·2·3·12.1](https://github.com/ucum-org/ucum/blob/d060c6d3dfe3b0deb196c190b8024d95385e0b92/LICENSE.md)

## 처음 사전 등록한 사례

| 사례 | 건수 | 확인할 결과 |
|---|---:|---|
| 원자 기호의 모든 순서쌍 | 225 | 값 1을 환산한다. 같은 차원의 49쌍은 수치와 단위가 일치하고 다른 차원의 176쌍은 `E_UNIT`이 난다. |
| 복합 단위와 경계값의 정상 환산 | 14 | 부피와 세제곱 길이, 비율·백분율, 시간당 양, 연속 나눗셈, 음수·0·분수, 다섯 인자의 환산을 확인한다. |
| 차원이 다른 복합식 | 6 | 면적과 부피, 시간과 역시간 등을 구별한다. 입력값 0에도 같은 규칙을 적용한다. |
| 시제품의 정밀도 한계 | 2 | 오라클은 여섯 질량 인자의 환산값을 정확히 반환한다. 시제품은 단위 배율을 기약분수로 썼을 때 분자나 분모가 2⁵³을 넘는 두 사례를 `E_UNIT`으로 거부한다. |

합계는 수치 환산 63건, 차원 불일치 182건, 시제품 정밀도 한계 2건이다. 정상 사례에서는 `check`가 출력 없이 성공해야 한다. `run`은 정확한 분수를 가장 가까운 이진64 값으로 반올림한 수치와 지정한 단위를 한 줄로 출력해야 한다. 목표가 단위 `1`이면 숫자만 출력한다. 사례 입력은 0 또는 부호가 있는 2의 거듭제곱으로 골라 값의 곱셈에서 추가 반올림이 생기지 않게 했다. 거부 사례에서는 두 명령 모두 출력 전에 종료 코드 1로 끝나고, 표준 오류의 해당 소스 행에 `E_UNIT`이 있어야 한다. [사례 목록과 복합식의 기대 분수](../../review/m1-units/corpus.json)

## 실행과 판독

다음 명령으로 Salus를 빌드하지 않고 저장된 기대값을 유리수 참조 계산 및 캐스트 규칙과 대조한다.

```sh
python3 -IB review/m1-units/rehearse.py --oracle-only
python3 -IB review/m1-units/rehearse.py --oracle-only --pressure-pairs
```

JSON 결과의 `scope`는 `oracle-only`다. 말뭉치 398건 또는 추가 압력 쌍 39건을 보고한다. 기대값이 모순되거나 사례 ID가 없으면 종료 코드 2를 반환한다. `--case`로 해당 집합의 한 사례를 선택할 수 있다. `--engines`나 `--salus`와 함께 쓸 수 없다. 엔진 간 동치 확인에는 별도 실행이 필요하다.

저장소 루트에서 Python 3.9 이상을 사용한다. 아래 첫 명령은 오라클만 실행해 `5/18`을 돌려준다. 이후 명령은 C++20 컴파일러와 GNU Make로 시제품을 빌드해 전체 사례를 대조한다.

```sh
python3 -B review/m1-units/oracle.py 1 g/h mg/s
make -C compiler/prototype
python3 -B review/m1-units/rehearse.py --salus compiler/prototype/build/salus
python3 -IB review/m1-units/rehearse.py --engines both
```

오라클에 넣는 수는 정수, 십진수, 과학 표기 또는 `-3/2` 같은 분수로 쓴다. 성공하면 종료 코드 0과 기약분수 값을, 차원이 다르면 1을, 입력 또는 결과의 수치 표현을 처리할 수 없으면 2를 돌려준다. 리허설의 종료 코드 0은 전체 사례 통과, 1은 시제품 결과 불일치, 2는 바이너리 실행이나 사례·오라클 문제로 비교를 끝낼 수 없음을 뜻한다. JSON의 `failures`에서 사례 ID와 실패 단계를 확인할 수 있다. [오라클](../../review/m1-units/oracle.py) · [시제품 대조기](../../review/m1-units/rehearse.py)

`--engines both`는 환산 가능한 사례마다 MIR을 실행하고, 네이티브 파일을 새로 빌드해 실행한다. 양쪽의 수치와 단위 표기를 오라클과 대조한 뒤 종료 코드·표준 출력·표준 오류가 서로 같은지도 검사한다. 거부 사례에서는 `check`, MIR 실행, 네이티브 빌드가 모두 소스 3행에서 같은 `E_UNIT` 진단을 내야 한다. `engine_passed`는 엔진별 오라클 통과 수, `passed`는 공통 검사와 엔진 간 비교까지 통과한 고유 사례 수다. 한 사례에서 두 엔진이 모두 틀려도 전체 실패 건수는 한 건이다.

한 사례만 다시 볼 때는 `python3 -B review/m1-units/rehearse.py --case mass-rate`처럼 ID를 지정한다. 원자 쌍도 `--case atom:mg:g`로 선택할 수 있다. 대조기와 오라클의 회귀 시험은 시제품을 빌드한 뒤 아래 명령으로 실행한다. [독립 명령줄 시험](../../tests/m1/test_unit_oracle.py)

```sh
python3 -IB -m unittest discover -s tests/m1 -p 'test_*.py' -v
```

## 2026-11-18 기술 리허설

당시 시제품의 `check`와 `run`으로 247건을 대조해 불일치 0건을 확인했다. UCUM 원본 XML을 별도로 읽어 재계산한 결과도 오라클과 일치했다. 원본 정의상 환산 가능한 65건에는 시제품의 정밀도 한계 사례 2건이 포함된다. 리터의 배율만 10배로 바꾼 별도 빌드에서는 6건의 수치 오류를 검출했다. 이 빌드는 1 L를 `0.01 m.m.m`로 출력했고 오라클의 기대값은 `0.001 m.m.m`였다.

검증 도구에서는 잘못 붙인 정밀도 한계 표지가 컴파일러의 오동작을 통과시키는 문제를 찾아 고쳤다. 도구가 이제 사례를 실행하기 전에 단위 배율로 그 표지를 검산한다. 오라클·대조기의 독립 시험 16개가 macOS의 Python 3.9와 3.13에서 각각 통과했다. 정식 G2에 사용할 두 엔진과 독립 담당자 검토는 후속 단계에 있다. [CI 실행 정의](../../.github/workflows/prototype-units.yml)

오라클과 대조기는 서로 다른 Claude Opus 세션에서 구현했다. 구현과 수정에 사용한 `claude-opus-5-5` 실행 4회분은 입력 96,152토큰(일반 26, 캐시 쓰기 38,373, 캐시 읽기 57,753), 출력 25,683토큰이었다. 첫 실행부터 마지막 수정 실행 종료까지 약 7분 55초가 걸렸고, 개별 실행 시간 합계는 약 4분 5초였다.

## 2026-11-19 MIR과 네이티브 대조

macOS arm64와 Ubuntu 24.04 x86-64 사용자 공간에서 `--engines both`를 실행했다. 각 환경에서 환산 63건, 차원 불일치 182건, 정밀도 한계 2건이 모두 기대값을 충족했고 두 엔진의 출력과 진단도 일치했다. Ubuntu에서는 Apple Silicon의 Rosetta로 x86-64 ELF를 실행했다.

회귀 시험에서는 두 엔진에 같은 잘못된 수치를 넣어도 오라클이 실패를 검출했다. 한쪽의 수치 표기만 바꾸거나 거부 진단의 열만 옮기면 엔진 간 대조에서 실패했다. 성공했다고 보고한 빌드가 실행 파일을 만들지 않으면 대조기는 해당 사례 ID와 종료 코드 2를 반환했다. [회귀 시험](../../tests/m1/test_unit_oracle.py) · [재현 명령](../usage.ko.md#단위-환산과-네이티브-메모리-검사-재현하기)

## 온도 환산과 반올림

### P1a 전 UCUM 원문 대조

2026-11-24에 M1이 고정한 XML을 게시자의 `v2.2` 태그 커밋 `d060c6d3dfe3b0deb196c190b8024d95385e0b92`에서 다시 받아 위 SHA-256과 일치함을 확인했다. XML과 본문에 적힌 명세 날짜는 2024-06-17이다. §8.11의 원문 대조에는 이 M1 기준판을 사용했다. [공식 v2.2 릴리스](https://github.com/ucum-org/ucum/releases/tag/v2.2) · [고정 XML 원본](https://raw.githubusercontent.com/ucum-org/ucum/d060c6d3dfe3b0deb196c190b8024d95385e0b92/ucum-essence.xml)

| 항목 | UCUM 2.2 정의와 Salus의 적용 |
|---|---|
| `K`, `[degR]` | `K`는 기본 단위이고 `[degR]`는 `(5/9) K`의 비율 단위다. Salus에서 두 온도점의 차이는 원래 간격과 같은 `K` 또는 `[degR]`로 내고, `K/h`·`[degR]/h` 같은 변화율을 허용한다. [§28 표 2](https://ucum.org/ucum#para-28) · [§43 표 17](https://ucum.org/ucum#para-43) |
| `Cel`, `[degF]` | XML은 두 코드를 특수 단위로 표시하고 함수 이름과 기준 단위를 준다. 본문의 역함수에 따라 섭씨값 `x`는 `x + 273.15` K, 화씨값 `x`는 `(x + 459.67) × 5/9` K다. 오라클은 이 배율과 원점을 유리수로 두며, 화씨에서 섭씨로의 정확한 계수는 `5/9`와 `−160/9`이다. Salus는 점 사이와 점에서 비율 단위로의 환산에 `as`를 허용한다. 비율 단위에서 점으로는 `Cel::from_absolute` 또는 `DegF::from_absolute`를 요구한다. 반올림 순서와 정적 거부는 Salus의 설계다. [§21·§23](https://ucum.org/ucum#para-21) · [§30 표 4](https://ucum.org/ucum#para-30) · [§43 표 17](https://ucum.org/ucum#para-43) · [Salus 타입·환산](../03-safety.ko.md#35-단위-타입ucum) |
| 특수 단위의 결합 | §22는 특수 단위의 일반 대수 연산을 제한하면서 숫자 계수·무차원 인수에 의한 스케일링과 Celsius의 SI 접두어를 정의한다. Salus 시제품의 온도점 표기는 더 좁다. 단독 `Cel`·`[degF]`를 받고, 스케일링된 `mCel`과 `1.Cel`·`Cel/1`을 거부한다. `[degRe]` 및 로그 단위 `[pH]`도 지원하지 않는다. 다른 특수 단위의 지원 여부는 이 대조에서 결정하지 않았다. [§22](https://ucum.org/ucum#para-22) · [온도점과 복합식 구현](../../compiler/prototype/units.cpp) |

기준판 `43834d2`의 `salus check`에서 단독·변화율 표기 3건의 허용과 제외 표기 5건의 `E_UNIT`을 확인했다. 점과 차이의 종류, `as`·명시 생성자와 복합식 거부를 다루는 프런트엔드 회귀는 3/3이었다. macOS arm64에서 `python3 -IB review/m1-units/rehearse.py --engines both`로 지원하는 `f64` 환산 398건을 MIR와 네이티브 각각에서 모두 재현했다. 다른 특수 단위의 지원, UCUM 전체 적합성과 P1a 착수 판정은 별도다. [프런트엔드 회귀](../../tests/unit/frontend.cpp) · [Salus의 환산 반올림](../02-syntax.ko.md#23-바인딩과-기본-타입)


온도 추가 당시에는 19개 원자의 순서쌍 361건과 복합식·경계값 36건을 사용했다. 총 397건 중 정상 환산은 87건, 차원 불일치는 302건, 정밀도 한계는 3건, 절대 온도로 명시해야 하는 형변환은 5건이다. 정상 사례는 정확한 수학값과 실행 규칙에 따른 이진64 기대값을 함께 기록한다. 곱셈과 덧셈을 각각 반올림하므로 13 °F의 섭씨 결과는 `-10.555555555555557`이다. 한 번에 반올림한 값을 내는 실행기를 별도로 넣어 시험이 실패하는지도 확인한다.

```sh
python3 -IB review/m1-units/oracle.py 13 '[degF]' Cel
python3 -IB review/m1-units/rehearse.py --engines both --case fahrenheit-separate-rounding
python3 -IB review/m1-units/rehearse.py --engines both --case ratio-expression-needs-constructor
```

첫 명령은 수학값 `-95/9`를 반환한다. 두 번째는 화씨값을 읽은 세부 연산의 반올림을, 세 번째는 비율 단위의 식을 `as`로 온도점에 넘길 때의 정적 거부를 검증한다. [분수 오라클](../../review/m1-units/oracle.py) · [시험 입력](../../review/m1-units/corpus.json)

Claude Opus(`claude-opus-5-5`)로 단위 정의·파서와 실행기 초안을 각각 작성했다. 두 호출은 5분 33초와 7분 21초가 걸렸다. 합계 입력 4,568,325토큰에는 캐시 읽기 4,388,520토큰이 포함되며 출력은 70,145토큰이었다.

## G2 최소 사례와 채택 기준

2026-11-24에 `kcenon`이 승인 대상 타깃마다 **서로 다른 최소 398건**을 채택했다. 채택 당시 기준 원자 19개의 모든 순서쌍(361건)과 지정한 복합식·경계 사례 37건으로 구성한다. `from`·`to`·`value`·변환 구문이 모두 같은 재실행은 한 건이다. 각 타깃에서 두 엔진이 같은 사례를 검증해도 한 건으로 센다. 이 수는 지원하는 `f64` 단위 환산 부분집합에서 빠진 방향·차원을 막는 최소 말뭉치다. 통계 표본이나 전체 UCUM 범위는 아니다. [말뭉치](../../review/m1-units/corpus.json)

| 판정 방향 | 최소 | 범위 |
|---|---:|---|
| 유한 `f64` 환산 | 88 | 오프셋이 0인 71건(동일 단위 포함)과 원점 이동 17건. 원자 변환, 비율·역수·복합식, 온도점 `as`·`from_absolute`, 십진 입력과 단계별 반올림을 덮는다. |
| 다른 차원 | 302 | 다른 원자 차원의 296쌍과 복합식 6건. 값이 0이어도 잘못된 단위는 거부한다. |
| 배율·오프셋 정밀도 거부 | 3 | 너무 큰 배율의 분자·분모 및 온도 오프셋의 분모를 다룬다. 2⁵³ 바로 양쪽에 있는 계수 경계를 촘촘히 시험한 수는 아니다. |
| 명시적 절대온도 생성자 필요 | 5 | `K`·`[degR]`와 복합 비율 척도에서 원점이 다른 점 단위로 바로 `as`를 시도한다. 올바른 생성자 호출은 정상 88건에 포함한다. |

성공 88건은 정식 판에서 각 지원 타깃의 MIR·네이티브에 대해 서식화하기 전 실제 binary64 비트를 독립 기대값과 대조할 것을 제안한다. 현 대조기는 십진 출력을 binary64로 읽어 수치와 단위 표기를 비교한다. 유한 비영값에서 정확히 왕복하는 출력이 있으면 그 수치의 기대 비트를 확인할 수 있다. 출력만으로는 내부 비트 보존이나 부호가 다른 0을 직접 관측하지 못한다. 정적 310건은 앞단이 거부하므로 두 엔진의 실행 표본이 아니다. 현재 하네스는 `check`·MIR 경로·네이티브 빌드의 `E_UNIT`과 소스 행을 검사하고 엔진 간 진단을 대조한다. 정식 판에서는 각 거부의 기대 사유와 소스 위치를 사례별로 고정하고, 잘못된 거부를 통과로 세지 않는다. [수치 의미론](../02-syntax.ko.md#23-바인딩과-기본-타입) · [두 엔진의 비교 범위](../04-dual-execution.ko.md#46-실행-결과-일치-보장)

건수와 구성 채택을 기록했다. 타깃·입력·오라클 판·비트 관측 방식·기대 진단의 P2 전 동결은 남아 있다. G0는 승인됐다. 정식 G2 판정은 대기 중이다. 오라클 계수는 고정한 UCUM 정의와 유리수 계산에서 도출하고, 처리계·사전 생성기의 구현이나 엔진 출력에서 가져오지 않는다. 새 사례를 별도 Sol 사전 검토에서 다시 유도한다. 정식 판은 각 승인 대상 타깃에서 최소 398건과 하위 구성을 모두 채운다. MIR와 네이티브는 각각 독립 오라클 및 기대 진단과 대조해 불일치 0건이어야 한다. 실행 오류·누락·범위 밖 이동은 통과로 세지 않고 사유를 기록한다. 정수 단위 환산은 현 `f64` 하네스 밖에 있다. 해당 기능이 비교 범위에 들어오면 정확한 정수 곱셈·넘침·손실 거부의 시험과 최소 구성을 따로 확정한다. DICOM HU 환산의 오라클과 건수는 G3b에서 별도로 다룬다. [G2·G3b 관문](../08-roadmap.ko.md#833-관문)

## 2026-11-24 비이진 십진 입력의 공통 오류 실험

`mass-rate-fractional-rounding`은 `0.1[g/h] as f64[mg/s]`를 관찰한다. UCUM의 `1 g = 1000 mg`, `1 h = 3600 s`에서 배율은 `5/18`, 입력의 수학값은 `1/10`, 정확한 결과는 `1/36`이다. Salus의 실행 규칙에 따라 `1/10`과 `5/18`을 각각 binary64로 읽은 뒤 곱을 한 번 반올림하면 `0x1.c71c71c71c71dp-6`이다. 유리수 `1/36`을 한 번만 반올림한 `0x1.c71c71c71c71cp-6`과 1 ULP 차이다. 기존 배율의 비온도 정상 사례는 입력이 0 또는 이진에서 정확한 2의 거듭제곱이었다. 이 사례는 입력 반올림이 배율 환산에 차이를 만드는 경계를 추가한다. [UCUM 2.2 정의](https://raw.githubusercontent.com/ucum-org/ucum/d060c6d3dfe3b0deb196c190b8024d95385e0b92/ucum-essence.xml) · [비교기 회귀 시험](../../tests/m1/test_unit_oracle.py)

macOS arm64에서 일반판은 두 엔진으로 `0.02777777777777778 mg/s`를 출력했고 오라클과 일치했다. 격리한 `024c0de`의 컴파일러에서 공유 환산 계수 `5/18`만 `std::nextafter(*scale, 0.0)`으로 한 ULP 낮췄다. 변형판의 MIR·네이티브는 모두 종료 코드 0, 빈 표준 오류, `0.027777777777777776 mg/s`로 서로 같았다. 두 실행의 종료·출력 일치는 위 변형판을 개별 실행해 확인했다. 오라클은 양쪽을 `wrong numeric value`로 거부하고 한 사례의 불일치 및 전체 종료 코드 1을 보고했다. 엔진별 판정이 실패하면 대조기는 별도의 엔진 간 비교를 실행하지 않는다. 이 변형은 공유 계수 한 곳을 확인한 검사다.

```sh
python3 -IB review/m1-units/oracle.py 0.1 g/h mg/s
python3 -IB review/m1-units/rehearse.py --engines both --case mass-rate-fractional-rounding
mutant_dir=$(mktemp -d)
git archive 024c0de compiler/prototype | tar -x -C "$mutant_dir"
python3 - "$mutant_dir/compiler/prototype/units.cpp" <<'PY'
from pathlib import Path
import sys

source = Path(sys.argv[1])
text = source.read_text()
old = '    return UnitConversion{*scale, *shift};'
assert text.count(old) == 1
source.write_text(text.replace('#include <array>\n', '#include <array>\n#include <cmath>\n').replace(old,
    '    const double mutated = *scale == 5.0 / 18.0 ? std::nextafter(*scale, 0.0) : *scale;\n'
    '    return UnitConversion{mutated, *shift};'))
PY
make -C "$mutant_dir/compiler/prototype" -j2
python3 -IB review/m1-units/rehearse.py --engines both --case mass-rate-fractional-rounding \
  --salus "$mutant_dir/compiler/prototype/build/salus"
```

## 현재 시제품에서의 재현 범위

저장소 루트에서 `python3 -IB review/m1-units/rehearse.py --engines both`를 실행하면 온도점·온도 차이와 비이진 십진 입력 1건까지 포함한 398건을 독립 기대값과 대조한다. 2026-11-24 macOS arm64의 일반판에서 이 398건이 모두 통과했다. 입력 말뭉치의 SHA-256은 `7210cb5592c52040c002f0f49a5141b1352c443b78e77956ef82ff07523c12f7`이다. 이 수는 시제품의 수치 출력·진단 관측이다. 일반 프로젝트의 `salus verify`는 그 프로젝트가 선언한 테스트를 세 엔진에서 실행한다. 단위 변환의 수학값과 반올림 근거는 이 문서의 오라클을 사용한다. [실행과 JSON 판독](../usage.ko.md#단위-환산과-네이티브-메모리-검사-재현하기)

## mm[Hg] 압력 단위의 추가 대조

UCUM 2.2 §44 표 18은 `1 m[Hg] = 133.3220 kPa`를 정하고, `m[Hg]`에 접두어를 허용한다. milli와 `1 Pa = 1 kg/(m·s²)`를 적용해 `1 mm[Hg] = 133.322 kg/(m·s²) = 133322 g/(m·s²)`를 얻는다. 컴파일러는 이 차원과 분해 `133322 = 2 × 7 × 89 × 107`을 사용한다. 복합식에서도 소인수 지수를 먼저 상쇄하고 기존 53비트 범위 안의 기약 분수만 한 번 반올림한다. `mm[Hg]`는 대소문자를 구별하는 원자 하나이며 `Pa` 표기 대신 이미 지원하는 `kg/m/s/s`를 써서 환산한다. [UCUM 2.2 §44 표 18](https://ucum.org/ucum#clinical) · [고정 원본 XML](https://raw.githubusercontent.com/ucum-org/ucum/d060c6d3dfe3b0deb196c190b8024d95385e0b92/ucum-essence.xml)

압력 원자 한 개를 추가한 뒤 기준 표기(무차원 `1` 포함)의 순서쌍은 20² = 400건이다. 이 가운데 이전 19² = 361건 외의 **39건**을 별도로 실행했다. MIR과 네이티브는 각각 39건 모두 기준값과 일치했다. 새 원자 자체의 항등 변환이 1건이고, 기존 19개 원자와의 양방향 차원 거부가 38건이다. G2의 채택 기준 398건과 고정 말뭉치·사전 생성기의 19개 표기는 유지한다. [보충 실행기](../../review/m1-units/rehearse.py) · [채택 기준](#g2-최소-사례와-채택-기준)

압력 배율은 항등 변환만으로 확인할 수 없다. 별도 단위 시험은 133322의 정확한 값, 배율 제곱, 역수, 네제곱의 정밀도 거부를 검사한다. 세 실행기 대조에서는 `1 mm[Hg]`를 `133322 g/m/s/s`와 `133.322 kg/m/s/s`로 환산하고, `66661 kg/m/s/s`를 `500 mm[Hg]`로 환산했다. 두 값의 단위는 그대로 각 표기로 출력된다. [단위 시험](../../tests/unit/frontend.cpp) · [세 실행기 대조](../../tests/g2/test_engine_parity.py)

```sh
python3 -IB review/m1-units/rehearse.py --engines both
python3 -IB review/m1-units/rehearse.py --pressure-pairs --engines both
python3 -IB tests/g2/test_engine_parity.py compiler/prototype/build/salus -k drop_order_contracts_units_and_coordinates
```
