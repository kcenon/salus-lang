"""세 실행 엔진(AST `run`, MIR `run --engine mir`, 네이티브 `build -o EXE` 뒤 EXE)의 동등성 경계.

사례마다 입력(소스·stdin·스케줄)과 손으로 적은 기대 출력(종료 코드·stdout 전체·stderr 전체)을 고정하고,
세 엔진이 모두 그 값을 내는지 정확히 대조한다. 한 엔진의 출력을 다른 엔진의 기대값으로 쓰지 않는다.

주제
- i32 산술: 경계값 조합 × `+ - * / %`, 단항 `-`, 비교 여섯 개를 Python으로 독립 계산한 오라클과 대조한다.
  stdin으로 사례를 고르는 프로그램 하나를 한 번만 빌드해 여러 입력으로 돌린다. 리터럴만 쓴 식(상수 접기)도 따로 본다.
- f64 표기: 가장 짧은 왕복 표현, 지수 표기 전환점, 음의 영, 비정규수, 리터럴 반올림.
- 태스크: 타이머·채널·원자·타임아웃 시나리오를 다섯 `--schedule` 순서에서 고정한다.
- 소멸 순서·부분 초기화, 계약 위반, 단위·좌표 출력(태스크가 없는 프로그램이므로 기본 순서로 한 번 실행한다).
- 재귀 깊이 한계 256(진입 프레임 포함)과 소멸자 예비 32프레임(합계 288)의 정확한 경계.
- 문자열: text:: 연산의 첨자·구분자 경계, UTF-8 폭 경계, 64 KiB·1 MiB 입력 줄, 1 MiB 동적 문자열.

단독 실행: python3 -IB tests/g2/test_engine_parity.py [컴파일러 경로]
"""
import contextlib
import itertools
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import NamedTuple, Tuple

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
ENGINES = ("ast", "mir", "native")
# `salus --help`의 다섯 이름 있는 순서다. tests/g2/test_engines.py의 check_effects도 이 다섯 가지를 쓴다.
ORDERS = ("receiver-first", "sender-first", "deadline-first", "store-first", "load-first")
STDERR_PREFIXES = ("audit:", "$SRC:")
GUARDS = '''module resources;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
fn make(label: str) -> Guard { Guard { label } }
'''


class Run(NamedTuple):
    """실행 사례 하나. events는 실행 순서대로 쓴 출력 줄(줄 끝 개행은 적지 않는다)이다.
    `audit:`로 시작하는 줄과 `$SRC:`로 시작하는 진단 줄은 stderr, 나머지는 stdout으로 간다.
    두 스트림을 따로 받아 각각 정확히 대조하고, 한 파이프로 합쳐 받아 순서까지 정확히 대조한다."""
    id: str
    pins: str                      # 무엇을 고정하는가
    basis: str                     # 근거 문서 절 또는 파일:행
    source: str
    code: int                      # 종료 코드
    events: Tuple[str, ...]
    orders: Tuple[str, ...] = ()   # 비어 있으면 --schedule 없이 한 번 실행한다(태스크 없는 프로그램).
    variants: Tuple[Tuple[str, Tuple[str, ...]], ...] = ()  # 특정 순서에서만 다른 events
    stdin: bytes = b""


def lines(*events):
    return tuple(events)


# ===== i32 산술 오라클 ===============================================================================
# 오라클 규칙(docs/usage.md#부호-있는-32비트-정수로-계산하기):
#  1. `+ - *`는 Python의 무한 정수로 정확히 계산한다. 정답이 [-2147483648, 2147483647] 밖이면 그 연산자 위치의
#     `[E_RUNTIME] i32 overflow in `op``와 종료 코드 1이다.
#  2. `/`와 `%`는 0 방향 절삭이다: `a / b`는 |a| // |b|에 부호를 붙이고, `a % b`는 |a| % |b|에 피제수 `a`의 부호를 붙인다.
#     b == 0이면 둘 다 `i32 division by zero`다. 절삭한 몫이 범위 밖인 경우(최솟값 / -1)와 `최솟값 % -1`은 규칙 1처럼
#     해당 연산자(`/`, `%`)의 넘침이다.
#  3. 단항 `-a`는 -a를 정확히 계산하고 범위 밖(최솟값)이면 `i32 overflow in `-``다.
#  4. 비교 `< <= == != >= >`는 Python 비교 결과를 `true`/`false`로 쓴다. 비교는 실패하지 않는다.
#  5. 실패하면 그 사례 뒤의 입력 줄은 실행하지 않는다(뒤에 붙인 "0 + 0"이 출력되지 않아야 한다).
I32_MIN, I32_MAX = -2**31, 2**31 - 1
I32_VALUES = (-2147483648, -2147483647, -1073741824, -46341, -46340, -2, -1, 0, 1, 2, 46340, 46341,
              1073741824, 2147483647)
# stdin 한 줄이 사례 하나다. "A OP B"(OP는 + - * / cmp) 또는 "A neg". 각 값은 문자열 패턴으로 고르며, 표에 없는
# 값은 assert(false)로 멈춘다. 연산마다 줄이 다르므로 진단의 행:열이 연산자를 가리고, 피연산자는 진단 앞에 쓴
# 되풀이 줄(`A OP B` 또는 `-(A)`)이 가린다.
I32_PROGRAM = r'''module oracle;
fn value(text: str) -> i32 {
    match text {
        "-2147483648" => -2147483648,
        "-2147483647" => -2147483647,
        "-1073741824" => -1073741824,
        "-46341" => -46341,
        "-46340" => -46340,
        "-2" => -2,
        "-1" => -1,
        "0" => 0,
        "1" => 1,
        "2" => 2,
        "46340" => 46340,
        "46341" => 46341,
        "1073741824" => 1073741824,
        "2147483647" => 2147483647,
        _ => { assert(false); 0 }
    }
}
fn main() {
    var line = io::read_line();
    while line != "" {
        let case = text::field(line, "\n", 0);
        let op = text::field(case, " ", 1);
        let a = value(text::field(case, " ", 0));
        if op == "neg" {
            io::println(f"-({a})");
            io::println(-a);
        } else {
            let b = value(text::field(case, " ", 2));
            io::println(f"{a} {op} {b}");
            match op {
                "+" => { io::println(a + b); }
                "-" => { io::println(a - b); }
                "*" => { io::println(a * b); }
                "/" => { io::println(a / b); }
                "%" => { io::println(a % b); }
                "cmp" => { io::println(f"{a < b} {a <= b} {a == b} {a != b} {a >= b} {a > b}"); }
                _ => { assert(false); }
            }
        }
        line = io::read_line();
    }
}
'''
# 연산별 진단 위치(행, 열)와 메시지에 쓰는 연산자 기호. test_tables_are_well_formed가 위치의 문자를 확인한다.
I32_SITES = {"+": (34, 40, "+"), "-": (35, 40, "-"), "*": (36, 40, "*"), "/": (37, 40, "/"),
             "%": (38, 40, "%"), "neg": (29, 25, "-")}
I32_SENTINEL = "0 + 0\n"


def i32_oracle(a, op, b):
    """규칙 1~4의 결과다. 성공이면 출력 줄(str), 실패면 ("fail", 진단 메시지)다."""
    if op == "cmp":
        return " ".join("true" if v else "false" for v in (a < b, a <= b, a == b, a != b, a >= b, a > b))
    if op == "neg":
        exact = -a
    elif op in ("/", "%"):
        if b == 0:
            return ("fail", "i32 division by zero")
        if op == "/":
            quotient = abs(a) // abs(b)
            exact = quotient if (a < 0) == (b < 0) else -quotient
        else:
            if a == I32_MIN and b == -1:
                return ("fail", "i32 overflow in `%`")
            rem = abs(a) % abs(b)
            exact = -rem if a < 0 and rem != 0 else rem
    else:
        exact = {"+": a + b, "-": a - b, "*": a * b}[op]
    if I32_MIN <= exact <= I32_MAX:
        return str(exact)
    return ("fail", f"i32 overflow in `{I32_SITES[op][2]}`")


def i32_cases():
    """(stdin 줄, 되풀이 줄, 오라클 결과)의 목록이다."""
    cases = [(f"{a} neg\n", f"-({a})", i32_oracle(a, "neg", None)) for a in I32_VALUES]
    for op in ("+", "-", "*", "/", "%", "cmp"):
        cases += [(f"{a} {op} {b}\n", f"{a} {op} {b}", i32_oracle(a, op, b))
                  for a, b in itertools.product(I32_VALUES, repeat=2)]
    return cases


I32_BASIS = "docs/usage.md#부호-있는-32비트-정수로-계산하기"
# 대표 사례는 오라클과 별도로 stderr 전체를 리터럴로 고정한다.
I32_LITERAL_RUNS = (
    Run("i32-add-max-plus-one", "최댓값 + 1은 `+` 위치(34:40)에서 넘치고 뒤 사례를 실행하지 않는다", I32_BASIS,
        I32_PROGRAM, 1, lines("2147483647 + 1", "$SRC:34:40: [E_RUNTIME] i32 overflow in `+`"),
        stdin=b"2147483647 + 1\n0 + 0\n"),
    Run("i32-sub-min-minus-one", "최솟값 - 1은 이항 `-` 위치(35:40)에서 넘친다", I32_BASIS,
        I32_PROGRAM, 1, lines("-2147483648 - 1", "$SRC:35:40: [E_RUNTIME] i32 overflow in `-`"),
        stdin=b"-2147483648 - 1\n0 + 0\n"),
    Run("i32-mul-46341-square", "46341 * -46341은 넘치고 46340 * 46340은 직전 사례에서 맞는다", I32_BASIS,
        I32_PROGRAM, 1, lines("46340 * 46340", "2147395600", "46341 * -46341",
                              "$SRC:36:40: [E_RUNTIME] i32 overflow in `*`"),
        stdin=b"46340 * 46340\n46341 * -46341\n0 + 0\n"),
    Run("i32-mul-half-range", "-1073741824 * 2는 최솟값에 정확히 맞고 1073741824 * 2는 넘친다", I32_BASIS,
        I32_PROGRAM, 1, lines("-1073741824 * 2", "-2147483648", "1073741824 * 2",
                              "$SRC:36:40: [E_RUNTIME] i32 overflow in `*`"),
        stdin=b"-1073741824 * 2\n1073741824 * 2\n"),
    Run("i32-div-min-by-minus-one", "최솟값 / -1은 `/` 위치에서 넘침이고 0 나눗셈과 같은 행:열이다", I32_BASIS,
        I32_PROGRAM, 1, lines("-2147483648 / -1", "$SRC:37:40: [E_RUNTIME] i32 overflow in `/`"),
        stdin=b"-2147483648 / -1\n0 + 0\n"),
    Run("i32-div-zero-by-zero", "-1 / 2는 0 방향 절삭으로 0(내림이면 -1)이고, 0 / 0은 넘침이 아니라 0 나눗셈이다",
        I32_BASIS, I32_PROGRAM, 1, lines("-1 / 2", "0", "0 / 0", "$SRC:37:40: [E_RUNTIME] i32 division by zero"),
        stdin=b"-1 / 2\n0 / 0\n0 + 0\n"),
    Run("i32-neg-min", "단항 `-`는 최솟값에서만 넘치고 위치는 29:25다", I32_BASIS,
        I32_PROGRAM, 1, lines("-(-2147483647)", "2147483647", "-(-2147483648)",
                              "$SRC:29:25: [E_RUNTIME] i32 overflow in `-`"),
        stdin=b"-2147483647 neg\n-2147483648 neg\n0 + 0\n"),
    Run("i32-unknown-operand", "표에 없는 피연산자는 오라클 프로그램 자체가 멈춘다(빈 결과로 통과하지 않는다)",
        "tests/g2/test_engine_parity.py I32_PROGRAM", I32_PROGRAM, 1,
        lines("$SRC:18:16: [E_RUNTIME] assertion failed"), stdin=b"3 + 1\n"),
    Run("i32-rem-signs-and-zero", "부호가 다른 `%`는 0 방향 절삭 나머지(피제수 부호), 0 나머지는 0 나눗셈이다",
        I32_BASIS, I32_PROGRAM, 1,
        lines("-46341 % 2", "-1", "46341 % -2", "1", "-46341 % -2", "-1", "0 % 0",
              "$SRC:38:40: [E_RUNTIME] i32 division by zero"),
        stdin=b"-46341 % 2\n46341 % -2\n-46341 % -2\n0 % 0\n0 + 0\n"),
    Run("i32-rem-min-by-minus-one", "최솟값 % -1은 `%` 위치(38:40)에서 넘침이고 뒤 사례를 실행하지 않는다",
        I32_BASIS, I32_PROGRAM, 1,
        lines("-2147483648 % -1", "$SRC:38:40: [E_RUNTIME] i32 overflow in `%`"),
        stdin=b"-2147483648 % -1\n0 + 0\n"),
)


def fold(expr):
    return f'module consts;\nfn main() {{\n    io::println("before");\n    let r: i32 = {expr};\n    io::println(r);\n}}\n'


# 피연산자가 모두 리터럴이어도 어느 엔진도 컴파일 시간에 넘침을 접어 없애지 않고, 실행 중 해당 연산자에서 멈춘다.
I32_FOLD_RUNS = (
    Run("i32-fold-double-negation", "--2147483648은 바깥 `-`(4:18)에서 넘친다", I32_BASIS,
        fold("--2147483648"), 1, lines("before", "$SRC:4:18: [E_RUNTIME] i32 overflow in `-`")),
    Run("i32-fold-add", "리터럴 2147483647 + 1도 실행 중 `+`(4:29)에서 넘친다", I32_BASIS,
        fold("2147483647 + 1"), 1, lines("before", "$SRC:4:29: [E_RUNTIME] i32 overflow in `+`")),
    Run("i32-fold-mul", "리터럴 -2147483648 * -1은 `*`(4:30)에서 넘친다", I32_BASIS,
        fold("-2147483648 * -1"), 1, lines("before", "$SRC:4:30: [E_RUNTIME] i32 overflow in `*`")),
    Run("i32-fold-inner-fits", "-(-2147483647 - 1): 안쪽 뺄셈은 맞고 바깥 부정(4:18)이 넘친다", I32_BASIS,
        fold("-(-2147483647 - 1)"), 1, lines("before", "$SRC:4:18: [E_RUNTIME] i32 overflow in `-`")),
    Run("i32-fold-in-range", "범위 안의 리터럴 식은 정확한 값이고 i32 최솟값의 f64 변환은 정확하다", I32_BASIS,
        '''module consts;
fn main() {
    let a: i32 = -2147483647 - 1;
    let b: i32 = 2147483647 - 2147483647;
    let c: i32 = -46340 * 46340;
    let d: i32 = -7 / 2;
    let e: i32 = 7 / -2;
    let f: i32 = -(-2147483647);
    io::println(a); io::println(b); io::println(c); io::println(d); io::println(e); io::println(f);
    io::println((a as f64) - 1.0);
}
''', 0, lines("-2147483648", "0", "-2147395600", "-3", "-3", "2147483647", "-2147483649")),
)


# ===== f64 표기 ==========================================================================================
# 근거: compiler/prototype/scalar_io.cpp:13(format_number). 사용자 문서에는 표기 규칙이 없다.
# 규칙: 0(음의 영 포함)은 "0", 절댓값이 1e15 미만인 정수는 소수부 없이, 그 밖은 정밀도 1..17 중 왕복하는 가장
# 짧은 %g 형식(지수는 e+NN/e-NN 두 자리 이상)이다. 단위가 있으면 공백과 단위를 덧붙인다.
class F64(NamedTuple):
    id: str
    pins: str
    expr: str      # io::println(EXPR)와 io::println(f"{EXPR}") 두 경로로 출력한다.
    text: str      # 두 경로 모두의 기대 출력 줄


F64_ROWS = (
    F64("sum-0.1-0.2", "왕복에 17자리가 필요하면 17자리를 쓴다", "0.1 + 0.2", "0.30000000000000004"),
    F64("third", "16자리로 왕복하는 값", "1.0 / 3.0", "0.3333333333333333"),
    F64("exact-two", "반올림으로 정수가 된 계산 결과는 소수부가 없다", "2.0 / 3.0 * 3.0", "2"),
    F64("e21", "1e21은 유효 숫자 한 자리로 왕복하므로 지수 표기다", "1e21", "1e+21"),
    F64("e-7", "작은 값의 지수는 두 자리로 채운다", "1e-7", "1e-07"),
    F64("neg-e-7", "음수 값의 지수 표기는 부호를 앞에 붙인다(단항 `-`를 1e-7에 적용한 값)", "-1e-7", "-1e-07"),
    F64("1e-4-fixed", "1e-4까지는 고정 소수점", "0.0001", "0.0001"),
    F64("1e-5-exp", "1e-5부터 지수 표기", "0.00001", "1e-05"),
    F64("below-1e15", "1e15 미만 정수는 15자리 그대로", "999999999999999.0", "999999999999999"),
    F64("at-1e15", "|v| >= 1e15이면 정수도 최단 왕복 %g 표기다. 1e15는 한 자리로 왕복해 지수 표기다(2p53-plus-one 행은 지수 없음)",
        "1e15", "1e+15"),
    F64("neg-1e15", "음수도 같은 경계(|v| >= 1e15)에서 최단 왕복 표기로 바뀐다", "-1e15", "-1e+15"),
    F64("1e15-minus-one", "계산으로 1e15 아래가 된 정수", "1e15 - 1.0", "999999999999999"),
    F64("fraction-near-1e15", "리터럴은 1e15 직전의 binary64 값(999999999999999.875, 1e15 - 0.125)으로 반올림된 비정수이고, "
        "최단 왕복 표기는 유효숫자 16자리(정수부 15자리, 소수부 한 자리)의 고정 소수점이다", "999999999999999.9",
        "999999999999999.9"),
    F64("2p53-plus-one", "2^53+1 리터럴은 짝수 쪽 2^53으로 반올림된다", "9007199254740993.0", "9007199254740992"),
    F64("e29", "2^53을 넘는 큰 값(binary64로는 정수 123456789012345677877719597056)은 16자리로 왕복하지 않아 "
        "유효숫자 17자리의 지수 표기다", "123456789012345678901234567890.0", "1.2345678901234568e+29"),
    F64("max", "최대 유한값", "1.7976931348623157e308", "1.7976931348623157e+308"),
    F64("min-normal", "최소 정규수", "2.2250738585072014e-308", "2.2250738585072014e-308"),
    F64("min-subnormal", "최소 비정규수는 한 자리로 왕복한다", "5e-324", "5e-324"),
    F64("neg-min-subnormal", "음의 최소 비정규수", "-5e-324", "-5e-324"),
    F64("half-subnormal", "최소 비정규수 / 2는 짝수 쪽 0으로 반올림된다", "5e-324 / 2.0", "0"),
    F64("literal-above-half", "최소 비정규수 절반보다 조금 큰 리터럴은 5e-324", "2.4703282292062328e-324", "5e-324"),
    F64("literal-below-half", "최소 비정규수 절반보다 조금 작은 리터럴은 0", "2.4703282292062327e-324", "0"),
    F64("literal-underflow", "1e-400 리터럴은 진단 없이 0이다(1e999는 실행 오류, test_engines.py)", "1e-400", "0"),
    F64("negative-zero-literal", "단항 `-`를 리터럴 0.0에 적용한 음의 영(문법상 부호는 리터럴이 아니라 단항 연산이다)은 "
        "0으로 쓴다", "-0.0", "0"),
    F64("negative-zero-product", "곱셈으로 생긴 음의 영도 0으로 쓴다", "0.0 * -1.0", "0"),
    F64("i32-min-widened", "i32 최솟값의 f64 변환은 정확한 정수", "wide(-2147483648)", "-2147483648"),
    F64("i32-max-scaled", "계산으로 1e15 이상이 된 정수도 최단 왕복 표기다. 유효 숫자 10자리가 지수 15보다 적어 지수 표기다", "wide(2147483647) * 1000000.0", "2.147483647e+15"),
    F64("unit-conversion", "단위 환산 결과의 반올림 오차를 그대로 쓰고 단위를 붙인다", "1e-7[g] as f64[mg]",
        "9.999999999999999e-05 mg"),
    F64("unit-negative-zero", "단위가 있는 음의 영(단항 `-`를 0.0[mm]에 적용)도 0이고 단위를 붙인다", "-0.0[mm]", "0 mm"),
    F64("point-components", "점의 각 성분도 같은 규칙", "Point3::<Lps>::new(-0.0[mm], 1e21[mm], 1e-7[mm])",
        "Point3<Lps>(0 mm, 1e+21 mm, 1e-07 mm)"),
)
F64_PROGRAM = ("module floats;\nfn wide(n: i32) -> f64 { n as f64 }\nfn main() {\n"
               + "".join(f"    io::println({row.expr});\n    io::println(f\"{{{row.expr}}}\");\n"
                         for row in F64_ROWS) + "}\n")


# ===== 태스크: 타이머·채널·원자·타임아웃 ===================================================================
SCHEDULE_DOC = "docs/usage.md#채널의-수신-순서-확인하기"
CLOCK_DOC = "docs/usage.md#가상-시계로-타임아웃-재현하기"
ATOMIC_DOC = "docs/usage.md#원자적-읽기의-반환값-확인하기"

TASK_RUNS = (
    Run("atomic-handshake", "send 전에 쓴 값은 recv 뒤에 보이고, ack 뒤에 쓴 값은 그 전에 보이지 않는다(다섯 순서 모두)",
        ATOMIC_DOC, '''module handshake;
async fn producer(x: AtomicI32, y: AtomicI32, go: Channel<i32>, done: Channel<i32>) {
    x.store(5); go.send(1).await; done.recv().await; y.store(9);
}
async fn consumer(x: AtomicI32, y: AtomicI32, go: Channel<i32>, done: Channel<i32>) {
    let token = go.recv().await;
    io::println(x.load() + token); io::println(y.load());
    done.send(0).await;
}
async fn main() {
    let x = AtomicI32::new(0); let y = AtomicI32::new(0);
    let go = channel::bounded(1); let done = channel::bounded(1);
    task::scope(async |s| { s.spawn(consumer(x, y, go, done)); s.spawn(producer(x, y, go, done)); }).await;
    io::println(y.load());
}
''', 0, lines("6", "0", "9"), ORDERS),
    Run("clock-monotonic-and-expired-scope", "시계는 0에서 시작하고 지난 시각 수면은 즉시 끝나 시계가 뒤로 가지 않는다. "
        "지난 기한의 스코프는 본문 없이 false, 끝난 스코프는 기한을 해제해 시계가 기한까지 가지 않는다. 기한 식은 한 번 평가한다",
        CLOCK_DOC, '''module clock;
fn once(n: i32) -> i32 { trace::audit("deadline"); n }
async fn main() {
    io::println(time::now());
    time::sleep_until(5).await;
    time::sleep_until(1).await;
    io::println(time::now());
    let ran = task::timeout_at(once(3), async |s| { io::println("skipped"); }).await;
    io::println(ran); io::println(time::now());
    let quick = task::timeout_at(once(2147483647), async |s| { time::sleep_until(6).await; }).await;
    io::println(quick); io::println(time::now());
    time::sleep_until(2147483647).await;
    io::println(time::now());
}
''', 0, lines("0", "5", "audit:deadline", "false", "5", "audit:deadline", "true", "6", "2147483647"), ORDERS),
    Run("deadline-equal-to-now", "기한이 현재 시각과 같으면 이미 지난 기한이라 본문을 실행하지 않고 false다. "
        "다음 틱 기한에서 기다리지 않는 본문은 true다. 현재 시각까지의 수면은 즉시 끝난다",
        CLOCK_DOC, '''module edge;
async fn main() {
    time::sleep_until(5).await;
    let at_now = task::timeout_at(5, async |s| { io::println("body at now"); }).await;
    io::println(at_now);
    let next = task::timeout_at(6, async |s| { io::println("body before next"); }).await;
    io::println(next);
    let wait_now = task::timeout_at(7, async |s| { time::sleep_until(5).await; io::println("slept to past"); }).await;
    io::println(wait_now); io::println(time::now());
}
''', 0, lines("false", "body before next", "true", "slept to past", "true", "5"), ORDERS),
    Run("timeout-cancels-descendants-spares-peer", "바깥 기한(4)이 자식 branch와 그 안쪽 스코프의 leaf까지 취소하고 바깥 "
        "스코프의 peer는 남긴다. 해제 순서 branch→leaf는 문서가 정하지 않은 현재 동작이다(test_cli는 순서를 보지 않음)",
        CLOCK_DOC, GUARDS + '''
async fn leaf() { let g = make("leaf"); time::sleep_until(9).await; io::println("late leaf"); }
async fn branch() {
    let g = make("branch");
    let inner = task::timeout_at(6, async |b| {
        task::scope(async |t| { t.spawn(leaf()); time::sleep_until(9).await; }).await;
    }).await;
    io::println(inner);
}
async fn peer() { time::sleep_until(5).await; io::println("peer"); }
async fn main() {
    task::scope(async |all| {
        all.spawn(peer());
        let done = task::timeout_at(4, async |s| { s.spawn(branch()); }).await;
        io::println(done); io::println(time::now());
        time::sleep_until(8).await;
    }).await;
    io::println(time::now());
}
''', 0, lines("audit:branch", "audit:leaf", "false", "4", "peer", "8"), ORDERS),
    Run("cancelled-waiters-leave-the-channel", "기한으로 취소된 수신자는 뒤에 보낸 값을 가져가지 않고, 취소된 송신자는 "
        "나중에 보내지 않는다", SCHEDULE_DOC, '''module channels;
async fn put(ch: Channel<i32>, n: i32) { ch.send(n).await; io::println("late"); }
async fn main() {
    let ch = channel::bounded(1);
    let got = task::timeout_at(3, async |s| { io::println(ch.recv().await); }).await;
    ch.send(41).await;
    let put_ok = task::timeout_at(6, async |s| { s.spawn(put(ch, 99)); }).await;
    io::println(got); io::println(put_ok); io::println(time::now());
    io::println(ch.recv().await);
    ch.send(-8).await; io::println(ch.recv().await);
}
''', 0, lines("false", "false", "6", "41", "-8"), ORDERS),
    Run("wake-before-deadline-and-tie", "기한 전에 깨운 자식이 있으면 true이고 시계는 그 틱에 머문다. 깨어남과 기한이 같은 "
        "틱이면 기한이 이긴다", CLOCK_DOC, '''module reply;
async fn reply(ch: Channel<i32>, tick: i32, n: i32) { time::sleep_until(tick).await; ch.send(n).await; }
async fn main() {
    let ch = channel::bounded(1);
    let first = task::timeout_at(4, async |s| { s.spawn(reply(ch, 3, 30)); io::println(ch.recv().await); }).await;
    io::println(time::now());
    let second = task::timeout_at(7, async |s| { s.spawn(reply(ch, 7, 70)); io::println(ch.recv().await); }).await;
    io::println(first); io::println(second); io::println(time::now());
}
''', 0, lines("30", "3", "true", "false", "7"), ORDERS),
    Run("independent-scopes-same-tick", "같은 틱에 만료되는 독립 스코프 둘이 수면 깨움보다 먼저 끝난다. load-first는 "
        "새 자식을 앞에 넣어 c가 a보다 먼저다", CLOCK_DOC, '''module peers;
async fn wait(name: str, tick: i32) {
    let ok = task::timeout_at(tick, async |s| { time::sleep_until(5).await; io::println(f"{name} woke"); }).await;
    io::println(f"{name} {ok} {time::now()}");
}
async fn main() {
    task::scope(async |s| { s.spawn(wait("a", 5)); s.spawn(wait("b", 6)); s.spawn(wait("c", 5)); }).await;
}
''', 0, lines("a false 5", "c false 5", "b woke", "b true 5"), ORDERS,
        (("load-first", lines("c false 5", "a false 5", "b woke", "b true 5")),)),
    Run("timeout-moved-capture", "기한 0은 본문을 건너뛰어 캡처가 이동하지 않고 main 끝에서 해제된다. 본문이 이동한 "
        "인수는 취소 때 false보다 먼저 해제된다", CLOCK_DOC, GUARDS + '''
async fn hold(g: Guard, tick: i32) { time::sleep_until(tick).await; io::println("held"); }
async fn main() {
    let early = make("early");
    let late = make("late");
    let skipped = task::timeout_at(0, async |s| { hold(early, 1).await; }).await;
    io::println(skipped);
    let cut = task::timeout_at(4, async |s| { hold(late, 9).await; }).await;
    io::println(cut);
}
''', 0, lines("false", "audit:late", "false", "audit:early"), ORDERS),
    Run("child-panic-preempts-timeout", "틱 2의 자식 패닉이 틱 4의 기한보다 먼저다. 부모 지역값, 대기 중인 형제 순서로 "
        "해제하고 false를 쓰지 않는다", CLOCK_DOC, GUARDS + '''
async fn parked() { let g = make("parked"); time::sleep_until(9).await; io::println("late"); }
async fn failing() { time::sleep_until(2).await; trace::audit("failing"); assert(false); }
async fn main() {
    let outer = make("outer");
    let done = task::timeout_at(4, async |s| { s.spawn(parked()); s.spawn(failing()); }).await;
    io::println(done);
}
''', 1, lines("audit:failing", "audit:outer", "audit:parked", "$SRC:6:75: [E_RUNTIME] assertion failed"), ORDERS),
    Run("channel-fifo-three-waiters", "한 채널의 수신 대기자는 대기 순서대로 값을 받는다. load-first는 마지막 자식부터 "
        "대기한다", SCHEDULE_DOC, '''module fifo;
async fn take(inbox: Channel<i32>, replies: Channel<i32>, tag: i32) {
    let value = inbox.recv().await;
    replies.send(tag + value).await;
}
async fn main() {
    let inbox = channel::bounded(1);
    let replies = channel::bounded(2);
    task::scope(async |s| {
        s.spawn(take(inbox, replies, 100));
        s.spawn(take(inbox, replies, 200));
        s.spawn(take(inbox, replies, 300));
        inbox.send(1).await; inbox.send(2).await; inbox.send(3).await;
        io::println(replies.recv().await); io::println(replies.recv().await); io::println(replies.recv().await);
    }).await;
}
''', 0, lines("101", "202", "303"), ORDERS, (("load-first", lines("301", "202", "103")),)),
    Run("nested-scope-join-order", "중첩 스코프는 자식이 모두 끝나야 합류한다. 순서마다 실행 기회의 차례가 다르며 "
        "세 엔진이 같은 차례를 따른다", SCHEDULE_DOC, '''module joins;
async fn leaf(n: i32) { io::println(f"leaf {n}"); }
async fn child(n: i32) {
    task::scope(async |inner| { inner.spawn(leaf(n)); inner.spawn(leaf(n + 10)); io::println(f"child {n} body"); }).await;
    io::println(f"child {n} joined");
}
async fn main() {
    task::scope(async |outer| { outer.spawn(child(1)); outer.spawn(child(2)); io::println("parent"); }).await;
    io::println("all joined");
}
''', 0, lines("parent", "child 1 body", "child 2 body", "leaf 1", "leaf 11", "leaf 2", "leaf 12",
              "child 1 joined", "child 2 joined", "all joined"), ORDERS,
        (("sender-first", lines("leaf 1", "leaf 2", "leaf 11", "parent", "leaf 12", "child 1 body",
                                "child 1 joined", "child 2 body", "child 2 joined", "all joined")),
         ("load-first", lines("parent", "child 2 body", "leaf 12", "leaf 2", "child 1 body", "leaf 11", "leaf 1",
                              "child 2 joined", "child 1 joined", "all joined")))),
    Run("atomic-identity-and-evaluation-order", "복제·배열·필드·인수로 넘긴 핸들은 같은 셀이고 새 셀은 독립이다. "
        "store의 수신자를 인수보다 먼저 한 번 평가하고, 소멸자의 store가 별칭에 보인다", ATOMIC_DOC, '''module atomics;
struct Holder { cell: AtomicI32; }
struct Reset { cell: AtomicI32; ~Reset() { trace::audit("reset"); self.cell.store(40); } }
fn put(cell: AtomicI32, n: i32) { cell.store(n); }
fn share(cell: AtomicI32) -> AtomicI32 { cell.clone() }
fn cell_of(c: AtomicI32) -> AtomicI32 { trace::audit("receiver"); c }
fn amount() -> i32 { trace::audit("argument"); -2147483648 }
fn main() {
    let a = AtomicI32::new(-7);
    let cells = [share(a), AtomicI32::new(11)];
    let h = Holder { cell: cells[0] };
    put(h.cell, 2147483647);
    io::println(a.load()); io::println(cells[1].load());
    cell_of(cells[1]).store(amount());
    io::println(h.cell.load()); io::println(cells[1].load());
    { let r = Reset { cell: a }; io::println(cells[0].load()); }
    io::println(h.cell.load());
}
''', 0, lines("2147483647", "11", "audit:receiver", "audit:argument", "2147483647", "-2147483648", "2147483647",
              "audit:reset", "40")),
)


# ===== 소멸 순서·부분 초기화, 계약, 단위·좌표 ==============================================================
DROP_DOC = "docs/usage.md#구조체의-소유권과-해제-순서-확인하기"
CONTRACT_DOC = "docs/usage.md#함수에-계약-붙이기"
UNIT_DOC = "docs/02-syntax.md#23-바인딩과-기본-타입"
NESTED = GUARDS + '''struct Inner { x: Guard; y: Guard; ~Inner() { trace::audit("inner"); } }
struct Outer { first: Guard; inner: Inner; tail: [Guard; 2]; ~Outer() { trace::audit("outer"); } }
'''
# 4행 f의 세 진입 조건은 왼쪽부터 평가한다. 열 21·34·46이 각 pre다.
CLAUSES = '''module clauses;
fn even(n: i32) -> bool { if n == 0 { true } else { odd(n - 1) } }
fn odd(n: i32) -> bool { if n == 0 { false } else { even(n - 1) } }
fn f(n: i32) -> i32 pre(even(n)) pre(n != 4) pre(10 / (n - 4) > 0) { io::println(f"body {n}"); n }
'''

SCALAR_RUNS = (
    Run("ucum-mercury-pressure", "원시 압력 부착과 양방향 환산, 정확히 상쇄되는 압력 비율",
        "docs/03-safety.md#35-단위-타입ucum",
        r'''module pressure;
fn main() {
    let raw: f64 = 1.0;
    let pressure: f64[mm[Hg]] = raw as f64[mm[Hg]];
    io::println(pressure);
    io::println(pressure as f64[g/m/s/s]);
    io::println(pressure as f64[kg/m/s/s]);
    io::println(66661.0[kg/m/s/s] as f64[mm[Hg]]);
    io::println(pressure / pressure);
}
''', 0, lines("1 mm[Hg]", "133322 g/m/s/s", "133.322 kg/m/s/s", "500 mm[Hg]", "1")),
    Run("drop-nested-complete", "완성된 구조체는 자기 소멸자 뒤에 필드를 선언 역순으로 해제한다. 배열 필드는 뒤 원소부터, "
        "안쪽 구조체는 자기 소멸자 뒤 필드 역순이다(초기화 순서와 무관)", DROP_DOC, NESTED + '''fn main() {
    let o = Outer { tail: [make("t0"), make("t1")], inner: Inner { y: make("y"), x: make("x") }, first: make("first") };
    io::println("built");
}
''', 0, lines("built", "audit:outer", "audit:t1", "audit:t0", "audit:inner", "audit:y", "audit:x", "audit:first")),
    Run("drop-nested-partial", "초기화 중 실패하면 만든 값을 만든 역순으로 해제한다: 미완성 배열의 t0, first, 완성된 "
        "inner(소멸자와 필드). 미완성 Outer의 소멸자는 실행하지 않는다", DROP_DOC, NESTED + '''fn stop() -> Guard { io::println("stop"); assert(false); make("never") }
fn main() {
    let before = make("before");
    let o = Outer { inner: Inner { y: make("y"), x: make("x") }, first: make("first"), tail: [make("t0"), stop()] };
    io::println("late");
}
''', 1, lines("stop", "audit:t0", "audit:first", "audit:inner", "audit:y", "audit:x", "audit:before",
              "$SRC:6:43: [E_RUNTIME] assertion failed")),
    Run("drop-owned-repeats", "길이 0 반복식의 초기값은 한 번 평가하고 즉시 해제한다. 길이 1 반복과 중첩 반복은 원소 "
        "하나를 소유하고 스코프 끝에서 역순으로 해제한다", "docs/usage.md#고정-길이-배열에서-원소-읽기", GUARDS + '''fn main() {
    let one = [make("solo"); 1];
    let none = [make("discarded"); 0];
    io::println(one.len() + none.len());
    let grid = [[make("cell"); 1]; 1];
    io::println(grid[0][0].label);
}
''', 0, lines("audit:discarded", "1", "cell", "audit:cell", "audit:solo")),
    Run("contract-first-pre-fails", "앞 호출은 통과하고 첫 pre(4:21)가 거짓이면 본문 전에 멈춘다", CONTRACT_DOC,
        CLAUSES + "fn main() { io::println(f(6)); io::println(f(1)); }\n", 1,
        lines("body 6", "6", "$SRC:4:21: [E_RUNTIME] precondition failed in `f`")),
    Run("contract-pre-short-circuit", "둘째 pre(4:34)가 거짓이면 0 나눗셈이 될 셋째 pre를 평가하지 않는다", CONTRACT_DOC,
        CLAUSES + "fn main() { io::println(f(4)); }\n", 1,
        lines("$SRC:4:34: [E_RUNTIME] precondition failed in `f`")),
    Run("contract-third-pre-fails", "앞 두 pre가 참이면 셋째 pre(4:46)를 평가해 그 위치로 보고한다", CONTRACT_DOC,
        CLAUSES + "fn main() { io::println(f(2)); }\n", 1,
        lines("$SRC:4:46: [E_RUNTIME] precondition failed in `f`")),
    Run("contract-panic-inside-pre", "조건식 안의 0 나눗셈은 계약 실패가 아니라 그 연산자(2:28)의 진단이다", CONTRACT_DOC,
        "module clauses;\nfn g(n: i32) -> i32 pre(10 / n > 0) { n }\nfn main() { io::println(g(0)); }\n", 1,
        lines("$SRC:2:28: [E_RUNTIME] i32 division by zero")),
    Run("contract-post-binder-and-return-paths", "post의 결과 이름은 같은 이름의 매개변수를 그 조건 안에서만 가린다. "
        "마지막 식과 조기 return 모두 post(3:21)를 검사한다", CONTRACT_DOC, '''module clauses;
fn f(n: i32) -> i32 post(n: n == 3) post(n == 7) { io::println(f"arg {n}"); 3 }
fn g(n: i32) -> i32 post(r: r > n) {
    if n < 0 { return n; }
    n + 1
}
fn main() {
    io::println(f(7));
    io::println(g(5));
    io::println(g(-2));
}
''', 1, lines("arg 7", "3", "6", "$SRC:3:21: [E_RUNTIME] postcondition failed in `g`")),
    Run("contract-main-post", "main의 post도 본문 출력 뒤 반환 시점에 검사한다", CONTRACT_DOC,
        'module clauses;\nfn main() post(false) {\n    io::println("body ran");\n    return;\n}\n', 1,
        lines("body ran", "$SRC:2:11: [E_RUNTIME] postcondition failed in `main`")),
    Run("contract-body-panic-before-post", "본문이 먼저 패닉하면 post 실패를 보고하지 않는다", CONTRACT_DOC,
        'module clauses;\nfn f(d: i32) -> i32 post(r: false) { io::println("enter"); 10 / d }\n'
        "fn main() { io::println(f(0)); }\n", 1,
        lines("enter", "$SRC:2:63: [E_RUNTIME] i32 division by zero")),
    Run("units-compound-output", "복합 단위의 곱·나눗셈·환산 결과와 단위 표기(공백 없이 정규화)", UNIT_DOC, '''module rates;
fn main() {
    let rate: f64[mg/h] = 2.0[mg/kg/h] * 3.0[kg];
    let conc = 3000.0[ug/mL];
    io::println(rate);
    io::println((rate / conc) as f64[mL/h]);
    io::println((250.0[mL] / 1.0[L]) as f64[1]);
    io::println((250.0[mL] / 1.0[L]) as f64[%]);
    io::println(13[mL] as f64[mm.mm.mm]);
    io::println(13[g/h] as f64[mg/s]);
    io::println(13[mm/min] as f64[cm/h]);
    io::println(13[mL/L] as f64[%]);
    let x: f64[mg / h] = 10[mg / h];
    io::println(x);
}
''', 0, lines("6 mg/h", "2 mL/h", "0.25", "25 %", "13000 mm.mm.mm", "3.611111111111111 mg/s", "78 cm/h", "1.3 %",
              "10 mg/h")),
    Run("units-dimensionless-and-scale-extremes", "무차원 값의 % 환산, 단위 없는 스칼라의 단위 부여, 큰·작은 배율 "
        "환산 결과", UNIT_DOC, '''module ratio;
fn ratio(x: f64[1]) -> f64[1] { x }
fn main() {
    io::println(ratio(0.25[1]) as f64[%]);
    io::println((2[mg] / 2[mg]) as f64[%]);
    let scalar: f64 = 0.25;
    io::println(scalar as f64[%]);
    io::println((50[%] as f64[1]) as f64[%]);
    io::println(0.25[1]);
    io::println(1[ug] as f64[kg]);
    io::println(1[kg] as f64[ug]);
    io::println(1[h] as f64[ms]);
}
''', 0, lines("25 %", "100 %", "0.25 %", "50 %", "0.25", "1e-09 kg", "1000000000 ug", "3600000 ms")),
    Run("coordinates-signed-zero-and-tiny", "flip_xy가 만든 음의 영 성분은 0 mm로 쓰고 아주 작은 z를 보존한다. 변환 뒤 "
        "같은 좌표계 거리", "docs/usage.md#ras와-lps를-맞춰-거리-계산하기", '''module coords;
fn main() {
    let a = Point3::<Lps>::new(0[mm], -0.0[mm], 1e-7[mm]);
    let r = Affine::<Lps, Ras>::flip_xy() * a;
    io::println(a); io::println(r);
    let b = Point3::<Ras>::new(3[mm], 4[mm], 1e-7[mm]);
    io::println(r.distance(b));
    io::println(Affine::<Ras, Lps>::flip_xy() * b);
}
''', 0, lines("Point3<Lps>(0 mm, 0 mm, 1e-07 mm)", "Point3<Ras>(0 mm, 0 mm, 1e-07 mm)", "5 mm",
              "Point3<Lps>(-3 mm, -4 mm, 1e-07 mm)")),
)


# ===== 재귀 깊이 ===========================================================================================
# 근거: compiler/prototype/syntax.hpp(call_limit = 256, 진입 프레임 포함 / cleanup_call_reserve = 32).
# 사용자 문서에는 이 한계가 없다. 진단 문구는 `recursion limit of N nested calls exceeded in `함수``다.
DEPTH_BASIS = "compiler/prototype/syntax.hpp (call_limit)"
RESERVE_BASIS = "compiler/prototype/syntax.hpp (cleanup_call_reserve)"


def frames(n):
    return f'''module depth;
struct Frame {{ n: i32; ~Frame() {{ trace::audit(f"drop {{self.n}}"); }} }}
fn dive(n: i32) -> i32 {{
    let f = Frame {{ n }};
    if n == 0 {{ 0 }} else {{ 1 + dive(n - 1) }}
}}
fn main() {{ io::println(dive({n})); }}
'''


def async_depth(n):
    return f'''module depth;
async fn down(n: i32) -> i32 {{ if n == 0 {{ 0 }} else {{ 1 + down(n - 1).await }} }}
async fn main() {{ io::println(down({n}).await); }}
'''


def task_depth(n):
    return f'''module depth;
fn count(n: i32) -> i32 {{ if n == 0 {{ 0 }} else {{ 1 + count(n - 1) }} }}
async fn worker(n: i32) {{ io::println(count(n)); }}
async fn main() {{ task::scope(async |s| {{ s.spawn(worker({n})); }}).await; }}
'''


def job_depth(n):
    return f'''module depth;
fn count(n: i32) -> i32 {{ if n == 0 {{ 0 }} else {{ 1 + count(n - 1) }} }}
async fn main() {{ task::scope(async |s| {{ s.spawn_parallel(count({n})); io::println(s.join_next().await); }}).await; }}
'''


def nested_depth(n):
    # 출력 내장 함수를 거치지 않고 동기 평가를 시작하며, 재귀마다 여러 피연산자가 쌓인다.
    nested = "0 + (" * 12 + "deep(n - 1)" + ")" * 12
    return f'''module depth;
fn deep(n: i32) -> i32 {{ if n == 0 {{ 0 }} else {{ 1 + ({nested}) }} }}
fn main() {{ let answer = deep({n}); io::println(answer); }}
'''


def contract_depth(n):
    return f'''module depth;
fn ok(n: i32) -> bool {{ n >= 0 }}
fn count(n: i32) -> i32 pre(ok(n)) {{ if n == 0 {{ 0 }} else {{ 1 + count(n - 1) }} }}
fn main() {{ io::println(count({n})); }}
'''


def reserve_depth(k):
    return f'''module depth;
fn burn(k: i32) -> i32 {{ if k == 0 {{ 0 }} else {{ 1 + burn(k - 1) }} }}
struct Frame {{ n: i32; ~Frame() {{ if self.n == 0 {{ trace::audit(f"burn {{burn({k})}}"); }} }} }}
fn dive(n: i32) -> i32 {{
    let f = Frame {{ n }};
    if n == 0 {{ 0 }} else {{ 1 + dive(n - 1) }}
}}
fn main() {{ io::println(dive(254)); }}
'''


def shallow_destructor(k):
    return f'''module depth;
fn burn(k: i32) -> i32 {{ if k == 0 {{ 0 }} else {{ 1 + burn(k - 1) }} }}
struct Frame {{ n: i32; ~Frame() {{ trace::audit(f"burn {{burn(self.n)}}"); }} }}
fn main() {{ let f = Frame {{ n: {k} }}; io::println("body"); }}
'''


def limit(line_col, n, name):
    return f"$SRC:{line_col}: [E_RUNTIME] recursion limit of {n} nested calls exceeded in `{name}`"


DEPTH_RUNS = (
    Run("depth-256-frames-with-guards", "main + dive 255프레임 = 256은 성공하고 가장 깊은 프레임부터 255개 가드를 "
        "해제한다", DEPTH_BASIS, frames(254), 0,
        tuple(f"audit:drop {n}" for n in range(0, 255)) + ("254",)),
    Run("depth-257-unwinds-every-guard", "257번째 호출(5:32)에서 멈추고 만들어진 가드 255개를 안쪽부터 해제한다",
        DEPTH_BASIS, frames(255), 1,
        tuple(f"audit:drop {n}" for n in range(1, 256)) + (limit("5:32", 256, "dive"),)),
    Run("depth-async-256", "async 재귀도 main 포함 256 await 호출까지 성공한다", DEPTH_BASIS, async_depth(254), 0,
        lines("254"), ORDERS),
    Run("depth-async-257", "async 재귀의 257번째 호출(2:59)에서 멈춘다", DEPTH_BASIS, async_depth(255), 1,
        lines(limit("2:59", 256, "down")), ORDERS),
    Run("depth-task-root-256", "생성한 태스크는 자기 async 함수를 1프레임으로 새로 센다: worker + count 255 = 256",
        DEPTH_BASIS, task_depth(254), 0, lines("254"), ORDERS),
    Run("depth-task-root-257", "태스크 안의 257번째 호출(2:54)에서 멈춘다", DEPTH_BASIS, task_depth(255), 1,
        lines(limit("2:54", 256, "count")), ORDERS),
    Run("depth-job-root-256", "CPU 잡은 제출한 함수를 1프레임으로 센다: count 256프레임은 성공한다", DEPTH_BASIS,
        job_depth(255), 0, lines("255"), ORDERS),
    Run("depth-job-root-257", "CPU 잡 안의 257번째 호출(2:54)에서 멈춘다", DEPTH_BASIS, job_depth(256), 1,
        lines(limit("2:54", 256, "count")), ORDERS),
    Run("depth-nested-256", "중첩된 산술식 안에서 main과 deep 255프레임이 끝까지 실행된다",
        DEPTH_BASIS, nested_depth(254), 0, lines("254")),
    Run("depth-nested-257", "산술식 중첩 깊이와 무관하게 257번째 호출 위치에서 멈춘다",
        DEPTH_BASIS, nested_depth(255), 1, lines(limit("2:114", 256, "deep"))),
    Run("depth-contract-call-256", "pre의 함수 호출도 중첩 호출이다: main + count 254 + ok = 256은 성공한다",
        DEPTH_BASIS, contract_depth(253), 0, lines("253")),
    Run("depth-contract-call-257", "가장 깊은 count의 pre 호출 ok가 257번째(3:29)다", DEPTH_BASIS, contract_depth(254),
        1, lines(limit("3:29", 256, "ok"))),
    Run("depth-destructor-reserve-288", "256프레임 바닥의 소멸자(257번째)와 burn 31프레임 = 288은 성공한다",
        RESERVE_BASIS, reserve_depth(30), 0, lines("audit:burn 30", "254")),
    Run("depth-destructor-reserve-289", "소멸자 예비까지 넘긴 289번째 호출(2:53)은 288 한계로 보고한다", RESERVE_BASIS,
        reserve_depth(31), 1, lines(limit("2:53", 288, "burn"))),
    Run("depth-shallow-destructor-288", "얕은 소멸자도 합계 288까지 쓸 수 있다: main + 소멸자 + burn 286 = 288",
        RESERVE_BASIS, shallow_destructor(285), 0, lines("body", "audit:burn 285")),
    Run("depth-shallow-destructor-289", "얕은 소멸자의 289번째 호출은 288 한계다", RESERVE_BASIS,
        shallow_destructor(286), 1, lines("body", limit("2:53", 288, "burn"))),
)

RAII_PARITY_SRC_PANIC = GUARDS + '''struct PanicOuter {
    a: Guard;
    b: Guard;
    ~PanicOuter() {
        trace::audit("outer-before-panic");
        assert(false);
        trace::audit("outer-after-panic");
    }
}
fn main() {
    let keep = make("caller-keep");
    {
        let p = PanicOuter { a: make("field-a"), b: make("field-b") };
        io::println("inside");
    }
    io::println("after");
}
'''


def _line_col(source, token):
    idx = source.index(token)
    prefix = source[:idx]
    return f"{prefix.count(chr(10)) + 1}:{len(prefix.rsplit(chr(10), 1)[-1]) + 1}"


RAII_PARITY_RUNS = (
    Run("raii-unboxed-partial-and-enum", "언박싱 RAII 구조체·열거형·배열의 부분 이동, ? 전파, 덮어쓰기, 패닉 정리가 세 엔진에서 같다",
        "compiler/prototype/codegen/mir_llvm.cpp", GUARDS + '''struct Pair { a: Guard; b: Guard; }
struct Outer {
    a: Guard;
    b: Guard;
    ~Outer() { trace::audit("outer-dtor"); }
}
enum Outcome { OkG(Guard), ErrG(Guard) }
fn make_out(ok: bool) -> Outcome {
    if ok { Outcome::OkG(make("ok-g")) } else { Outcome::ErrG(make("err-g")) }
}
fn try_res(ok: bool) -> Result<i32, Guard> {
    let r: Result<Guard, Guard> = if ok { Ok(make("res-ok")) } else { Err(make("res-err")) };
    let v = r?;
    io::println(v.label);
    Ok(7)
}
fn overwrite_panic() {
    var arr = [make("arr0"), make("arr1")];
    arr[0] = make("arr0-new");
    let first = arr[0].label;
    io::println(first);
}
fn main() {
    {
        var p = Pair { a: make("p-a"), b: make("p-b") };
        let moved_a = p.a;
        io::println(moved_a.label);
    }
    {
        let o = Outer { a: make("o-a"), b: make("o-b") };
        let chosen = if true { make("c1") } else { make("c2") };
        io::println(chosen.label);
    }
    match make_out(false) {
        Outcome::OkG(g) => io::println(g.label),
        Outcome::ErrG(e) => io::println(e.label),
    }
    let _ = try_res(true);
    let _ = try_res(false);
    overwrite_panic();
}
''', 0, lines(
        "p-a", "audit:p-a", "audit:p-b",
        "c1", "audit:c1", "audit:outer-dtor", "audit:o-b", "audit:o-a",
        "err-g", "audit:err-g",
        "res-ok", "audit:res-ok",
        "audit:res-err",
        "audit:arr0", "arr0-new", "audit:arr1", "audit:arr0-new",
    )),
    Run("raii-dtor-panic-drops-children", "~Outer()가 패닉으로 언와인드해도 남은 필드 b, a가 역순으로 해제된다",
        "compiler/prototype/codegen/mir_llvm.cpp", RAII_PARITY_SRC_PANIC,
        1, lines("inside", "audit:outer-before-panic", "audit:field-b", "audit:field-a", "audit:caller-keep",
                 f"$SRC:{_line_col(RAII_PARITY_SRC_PANIC, 'assert(false)')}: [E_RUNTIME] assertion failed")),
    Run("raii-async-await-drop", "async fn 안의 언박싱 RAII 가드가 .await 경계를 넘어 살아 있다가 역순으로 해제된다",
        "compiler/prototype/codegen/mir_llvm.cpp", GUARDS + '''async fn child() {
    let g1 = make("async-1");
    time::sleep_until(1).await;
    let g2 = make("async-2");
    io::println(g1.label);
    io::println(g2.label);
}
async fn main() {
    let root = make("main-root");
    child().await;
}
''', 0, lines("async-1", "async-2", "audit:async-2", "audit:async-1", "audit:main-root"), ORDERS),
)


# ===== 문자열 ==============================================================================================
TEXT_DOC = "docs/usage.md#실행-중-표준-입력에서-읽기"
LINES_INPUT = ("\n" + "a" * 65535 + "\n" + "é" * 32768 + "\n" + "ab" * 40000 + "c\n" + "\r\n"
               + "z" * 1000000).encode()

TEXT_RUNS = (
    Run("text-literal-boundaries", "필드 첨자 i32 양끝·범위 밖, 구분자보다 짧은 나머지, 원문보다 긴 구분자, 다중 바이트 "
        "구분자, 결합 문자의 스칼라 단위 비교, UTF-8 폭 경계(1·2·3·4바이트)의 바이트 수와 원래 바이트 출력",
        TEXT_DOC, r'''module texts;
fn show(label: str, value: str) { io::println(f"{label}=[{value}]"); }
fn main() {
    let row = "a,,b,";
    io::println(text::field_count(row, ","));
    show("first", text::field(row, ",", 0));
    show("empty", text::field(row, ",", 1));
    show("last", text::field(row, ",", 3));
    show("past", text::field(row, ",", 4));
    show("max", text::field(row, ",", 2147483647));
    show("min", text::field(row, ",", -2147483648));
    io::println(text::field_count("aaa", "aa"));
    show("rest", text::field("aaa", "aa", 1));
    io::println(text::field_count("ab", "abc"));
    show("whole", text::field("ab", "abc", 0));
    show("emoji", text::field("가😀나😀", "😀", 1));
    io::println(text::field_count("😀😀", "😀"));
    io::println(text::byte_len("\u{7f}\u{80}\u{7ff}\u{800}\u{ffff}\u{10000}\u{10ffff}"));
    io::println(text::byte_len("e\u{301}"));
    io::println(text::contains_only("e\u{301}", "\u{e9}"));
    io::println(text::contains_only("\u{e9}", "e\u{301}"));
    io::println(text::contains_only("e\u{301}e", "\u{301}e"));
    io::println("a\0" == "a");
    io::println("\u{1}\t\r|\u{7f}\u{80}\u{7ff}\u{800}\u{ffff}\u{10000}\u{10ffff}|");
}
''', 0, lines("4", "first=[a]", "empty=[]", "last=[]", "past=[]", "max=[]", "min=[]", "2", "rest=[a]", "1",
              "whole=[ab]", "emoji=[나]", "3", "19", "3", "false", "false", "true", "false",
              "\x01\t\r|\x7f\x80߿ࠀ￿\U00010000\U0010ffff|")),
    Run("text-input-line-sizes", "빈 줄, 64 KiB 경계(65535·65536 바이트 본문), 2바이트 문자 32768개, 구분자 40000개, "
        "CRLF, 개행 없는 1 MiB 마지막 줄을 잘림 없이 읽는다", TEXT_DOC, r'''module lines;
fn main() {
    var line = io::read_line();
    var n: i32 = 0;
    while line != "" {
        n += 1;
        let body = text::field(line, "\n", 0);
        io::println(f"{n}: {text::byte_len(line)} bytes, {text::field_count(body, "ab")} fields, tail [{text::field(body, "ab", 40000)}]");
        if n == 3 { io::println(body); }
        line = io::read_line();
    }
    io::println(f"{n} lines");
}
''', 0, lines("1: 1 bytes, 1 fields, tail []", "2: 65536 bytes, 1 fields, tail []",
              "3: 65537 bytes, 1 fields, tail []", "é" * 32768, "4: 80002 bytes, 40001 fields, tail [c]",
              "5: 2 bytes, 1 fields, tail []", "6: 1000000 bytes, 1 fields, tail []", "6 lines"),
        stdin=LINES_INPUT),
    Run("text-dynamic-growth", "보간을 되풀이한 1048575바이트 동적 문자열의 길이·필드 수·끝 필드·자기 비교", TEXT_DOC,
        '''module growth;
fn main() {
    var s = "";
    var n: i32 = 0;
    while n < 20 { s = f"{s}{s}x"; n += 1; }
    io::println(text::byte_len(s));
    io::println(text::field_count(s, "x"));
    io::println(text::field_count(s, "xx"));
    io::println(text::field(s, "xx", 524287));
    io::println(s == f"{s}");
}
''', 0, lines("1048575", "1048576", "524288", "x", "true")),
)

CELL_RUNS = (
    Run("owned-cell", "셀을 독립적으로 소유하고 읽은 값을 다음 인자의 변경에서 보존한다",
        "docs/03-safety.md#39-동시성-안전", r'''module cells;
fn rewrite(cell: Cell<i32>, replacement: i32) -> Cell<i32> {
    cell.set(replacement);
    cell
}
fn show(a: i32, b: i32) { io::println(f"{a} {b}"); }
fn main() {
    var value: i32 = 8;
    let first = Cell::new(value);
    value = 3;
    let second = Cell::new(value);
    let moved = rewrite(first, 13);
    show(moved.get(), { moved.set(21); moved.get() });
    moved.set({ moved.set(34); moved.get() + 1 });
    show(moved.get(), second.get());
}
''', 0, lines("13 21", "35 3")),
    Run("shared-cell", "공유 인자의 갱신과 같은 위치 읽기, 어휘적 대여 종료 뒤 소유자 이동",
        "review/p1a-semantics/README.md#p1a-시제품의-셀과-공유-대여", r'''module cells;
fn change(a: &Cell<i32>, b: &Cell<i32>, value: i32) -> i32 {
    a.set(value);
    b.get()
}
fn forward(a: &Cell<i32>, b: &Cell<i32>, value: i32) -> i32 {
    change(a, b, value)
}
fn main() {
    var owner = Cell::new(3);
    {
        let first: &Cell<i32> = &owner;
        let alias = first;
        io::println(forward(first, alias, 5));
        { let owner = Cell::new(9); io::println(owner.get()); }
        io::println(change(&owner, alias, 15));
    }
    let moved = owner;
    io::println(moved.get());
    owner = Cell::new(8);
    io::println(change(&owner, &owner, 25));
    owner = Cell::new(7);
    io::println(owner.get());
}
''', 0, lines("5", "9", "15", "15", "25", "7")),
)


CLOSURE_RUNS = (
    Run("move-closure-viewer", "실제 뷰어 축소 소스의 두 단언을 통과한다",
        "review/p1a-semantics/viewer_callback.sal",
        (ROOT / "review/p1a-semantics/viewer_callback.sal").read_text(encoding="utf-8"), 0, lines()),
    Run("move-closure-instances", "호출 사이의 셀 변경, 같은 선언의 새 인스턴스, 스칼라 스냅숏",
        "review/p1a-semantics/README.md",
        r'''module closures;
fn read(value: &Cell<i32>) -> i32 { value.get() }
fn session(initial: i32) -> i32 {
    let owner = Cell::new(initial);
    let advance = move |delta: i32| { owner.set(owner.get() + delta); read(&owner) };
    let first = advance(2);
    first * 100 + advance(3)
}
fn main() {
    var factor: i32 = 2;
    let take = move || { factor };
    factor = 5;
    assert(take() == 2);
    let shadowed = Cell::new(8);
    let shadow = move |shadowed: i32| { shadowed + 3 };
    assert(shadow(3) == 6);
    assert(shadowed.get() == 8);
    io::println(session(10));
    io::println(session(40));
}
''', 0, lines("1215", "4245")),
)


UNSIGNED_RUNS = (
    Run("small-unsigned-storage-and-casts", "부호 없는 폭의 최댓값·비교·배열·필드·실수 확장·잡 캡처",
        "docs/02-syntax.md#23-바인딩과-기본-타입",
        r'''module widths;
struct Packet { flag: u8; sample: u16; }
fn packet(flag: u8) -> Packet {
    let samples: [u16; 3] = [0, 32768, 65535];
    Packet { flag, sample: samples[2] }
}
fn to_signed(n: u16) -> i32 { n as i32 }
fn zero() -> u8 { if true { 0 } else { 255 } }
async fn main() {
    let payload = packet(255);
    assert(payload.sample > 32768);
    assert(0 == zero());
    io::println(payload.flag);
    io::println(f"{payload.sample} {(payload.flag as f64) + 0.5} {(payload.sample as f64) + 0.5}");
    task::scope(async |s| {
        s.spawn_parallel(to_signed(payload.sample));
        io::println(s.join_next().await);
    }).await;
}
''', 0, lines("255", "65535 255.5 65535.5", "65535")),
)



CONST_RUNS = (
    Run("block-const-and-u32-storage", "접힌 정수 상수·렉시컬 가림·32비트의 최댓값과 명시적 확장",
        "docs/02-syntax.md#23-바인딩과-기본-타입",
        r'''module limits;
struct Packet { value: u32; }
fn pack(raw: u32) -> Packet { Packet { value: raw } }
fn expand(byte: u8, half: u16) -> [u32; 2] { [byte as u32, half as u32] }
fn main() {
    const MAX_BED: u32 = 600;
    {
        const MAX_BED: u32 = 40000 + 25536;
        io::println(MAX_BED);
    };
    io::println(MAX_BED);
    const WORD: u32 = 65536 * 65535 + 65535;
    let values: [u32; 2] = [0, WORD];
    let payload = pack(values[1]);
    assert(payload.value > 2147483648);
    assert(values[0] == 0);
    let narrow = expand(255, 65535);
    io::println(payload.value);
    io::println(f"{narrow[0]} {narrow[1]} {payload.value} {(payload.value as f64) + 0.5}");
}
''', 0, lines("65536", "600", "4294967295", "255 65535 4294967295 4294967295.5")),
)


I64_RUNS = (
    Run("signed-i64-storage-and-into", "원문 into 문맥·수신자 한 번 평가·부호/0 확장과 전체 i64 경계",
        "docs/02-syntax.md#23-바인딩과-기본-타입",
        r'''module wide;
struct Reading { sample: i64; }
fn receive() -> i32 { trace::audit("receiver"); -2147483648 }
fn pack(x: i64) -> Reading { Reading { sample: x } }
fn widen(x: u32) -> i64 { x.into() }
fn main() {
    let x: i32 = receive();
    let z: i64 = x.into();
    assert(z == -2147483648);
    let values: [i64; 3] = [-9223372036854775808, 9007199254740993, 9223372036854775807];
    assert(values[0] < values[2]);
    let reading = pack(receive().into());
    assert(reading.sample == z);
    let unsigned_value: u32 = 4294967295;
    let signed: i64 = widen(unsigned_value);
    let manual = x as i64;
    io::println(z);
    io::println(signed);
    io::println(manual);
    io::println(f"{values[0]} {values[1]} {values[2]}");
}
''', 0, lines("audit:receiver", "audit:receiver", "-2147483648", "4294967295", "-2147483648",
               "-9223372036854775808 9007199254740993 9223372036854775807")),
)


RESULT_RUNS = (
    Run("range-checked-result-and-cleanup", "변환 경계와 Err 정리, 인자 한 번 평가, 성공·실패의 순서",
        "docs/02-syntax.md#23-바인딩과-기본-타입",
        r'''module checked;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
struct Pair { guard: Guard; byte: u8; }
fn input(n: i32) -> i32 { trace::audit("input"); n }
fn convert(n: i32) -> Result<u8> {
    let outer = Guard { label: "outer" };
    let pair = Pair { guard: Guard { label: "field" }, byte: u8::try_from(input(n))? };
    trace::audit("converted");
    Result::Ok(pair.byte)
}
fn consume(n: i32) -> Result<void, Error> {
    let caller = Guard { label: "caller" };
    let byte = convert(n)?;
    io::println(byte);
}
fn observe(n: i32) {
    match consume(n) {
        Result::Ok => trace::audit("ok"),
        Result::Err(Error::OutOfRange(file, line, column)) => {
            assert(file == 0);
            assert(line == 7);
            assert(column == 62);
            trace::audit("err");
        },
    };
}
fn main() {
    observe(-1);
    observe(0);
    observe(255);
    observe(256);
    observe(300);
}
''', 0, lines(
        "audit:input", "audit:field", "audit:outer", "audit:caller", "audit:err",
        "audit:input", "audit:converted", "audit:field", "audit:outer", "0", "audit:caller", "audit:ok",
        "audit:input", "audit:converted", "audit:field", "audit:outer", "255", "audit:caller", "audit:ok",
        "audit:input", "audit:field", "audit:outer", "audit:caller", "audit:err",
        "audit:input", "audit:field", "audit:outer", "audit:caller", "audit:err")),
    Run("propagated-err-runs-postcondition", "Err 반환도 정리 후 보통 반환의 사후조건을 거친다",
        "docs/02-syntax.md#23-바인딩과-기본-타입",
        r'''module checked;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
fn bad() -> Result<u8> post(false) {
    let guard = Guard { label: "drop" };
    let byte = u8::try_from(256)?;
    trace::audit("unexpected");
    Result::Ok(byte)
}
fn main() { let _ = bad(); }
''', 1, lines("audit:drop", "$SRC:3:24: [E_RUNTIME] postcondition failed in `bad`")),
)


I64_ARITH_RUNS = (
    Run("i64-boundary-arith-and-shifts", "i64 경계 사칙연산·절삭 나눗셈/나머지·부호 확장 시프트·비트 연산",
        "docs/02-syntax.md#23-바인딩과-기본-타입",
        r'''module i64ops;
fn main() {
    let min: i64 = -9223372036854775808;
    let max: i64 = 9223372036854775807;
    let seven: i64 = -7;
    let two: i64 = 2;
    let neg_two: i64 = -2;
    io::println(max - 1);
    io::println(min + 1);
    io::println(seven / two);
    io::println(seven % two);
    io::println((-seven) % neg_two);
    io::println(seven % neg_two);
    io::println(-(-9223372036854775807 as i64));
    let shl: i64 = (1 as i64) << 63;
    let ashr: i64 = min >> 62;
    let zero_shift: i64 = max << 0;
    io::println(shl == min);
    io::println(ashr);
    io::println(zero_shift == max);
    io::println((0xF0F0 as i64) & (0x0FF0 as i64));
    io::println((0xF000 as i64) | (0x00F0 as i64));
    io::println((0xFF00 as i64) ^ (0x0FF0 as i64));
    io::println(~(0 as i64));
}
''', 0, lines("9223372036854775806", "-9223372036854775807", "-3", "-1", "1", "-1", "9223372036854775807",
              "true", "-2", "true", "240", "61680", "61680", "-1")),
    Run("i64-add-overflow", "i64 최댓값 + 1은 `+` 위치에서 넘친다",
        "compiler/prototype/i32.cpp",
        'module m;\nfn main() {\n    let a: i64 = 9223372036854775807;\n    io::println("before");\n'
        '    io::println(a + 1);\n    io::println("after");\n}\n',
        1, lines("before", "$SRC:5:19: [E_RUNTIME] i64 overflow in `+`")),
    Run("i64-min-rem-overflow", "i64 최솟값 % -1은 `%` 위치에서 넘친다",
        "compiler/prototype/i32.cpp",
        'module m;\nfn main() {\n    let a: i64 = -9223372036854775808;\n    let b: i64 = -1;\n'
        '    io::println("before");\n    io::println(a % b);\n    io::println("after");\n}\n',
        1, lines("before", "$SRC:6:19: [E_RUNTIME] i64 overflow in `%`")),
    Run("i64-neg-min-overflow", "i64 최솟값 단항 `-`은 넘친다",
        "compiler/prototype/i32.cpp",
        'module m;\nfn main() {\n    let a: i64 = -9223372036854775808;\n'
        '    io::println("before");\n    io::println(-a);\n    io::println("after");\n}\n',
        1, lines("before", "$SRC:5:17: [E_RUNTIME] i64 overflow in `-`")),
    Run("i64-shift-range-trap", "i64 음수 시프트 횟수는 범위 오류로 멈춘다",
        "compiler/prototype/i32.cpp",
        'module m;\nfn main() {\n    let a: i64 = 1;\n    let s: i64 = -1;\n'
        '    io::println("before");\n    io::println(a << s);\n    io::println("after");\n}\n',
        1, lines("before", "$SRC:6:19: [E_RUNTIME] i64 shift count out of range [0, 63]")),
)


U32_U64_SHIFT_RUNS = (
    Run("u32-u64-arith-and-logical-shifts", "u32·u64 MSB 논리 시프트·경계 산술·비트 연산",
        "docs/02-syntax.md#23-바인딩과-기본-타입",
        r'''module unsigned_ops;
fn main() {
    let u32_max: u32 = 4294967295;
    let u32_hi: u32 = (1 as u32) << 31;
    io::println(u32_hi >> 31);
    io::println(u32_max - u32_hi);
    io::println(u32_hi % (7 as u32));
    io::println((0xF0F0 as u32) & (0x0FF0 as u32));
    io::println(~(0xFFFFFF00 as u32));
    let u64_max: u64 = ~0;
    let u64_hi: u64 = (1 as u64) << 63;
    io::println(u64_hi >> 63);
    io::println(u64_max - u64_hi);
    io::println(u64_hi / (2 as u64));
    io::println(u64_hi % (97 as u64));
}
''', 0, lines("1", "2147483647", "2", "240", "255", "1", "9223372036854775807", "4611686018427387904", "79")),
    Run("u32-add-overflow", "u32 최댓값 + 1은 넘친다",
        "compiler/prototype/i32.cpp",
        'module m;\nfn main() {\n    let a: u32 = 4294967295;\n    io::println("before");\n'
        '    io::println(a + 1);\n    io::println("after");\n}\n',
        1, lines("before", "$SRC:5:19: [E_RUNTIME] u32 overflow in `+`")),
    Run("u32-shift-range-trap", "u32 시프트 횟수 32는 범위 오류다",
        "compiler/prototype/i32.cpp",
        'module m;\nfn main() {\n    let a: u32 = 1;\n    let s: u32 = 32;\n'
        '    io::println("before");\n    io::println(a << s);\n    io::println("after");\n}\n',
        1, lines("before", "$SRC:6:19: [E_RUNTIME] u32 shift count out of range [0, 31]")),
    Run("u64-sub-underflow", "u64 0 - 1은 아래넘침이다",
        "compiler/prototype/i32.cpp",
        'module m;\nfn main() {\n    let a: u64 = 0;\n    io::println("before");\n'
        '    io::println(a - 1);\n    io::println("after");\n}\n',
        1, lines("before", "$SRC:5:19: [E_RUNTIME] u64 overflow in `-`")),
    Run("u64-shift-range-trap", "u64 시프트 횟수 64는 범위 오류다",
        "compiler/prototype/i32.cpp",
        'module m;\nfn main() {\n    let a: u64 = 1;\n    let s: u64 = 64;\n'
        '    io::println("before");\n    io::println(a >> s);\n    io::println("after");\n}\n',
        1, lines("before", "$SRC:6:19: [E_RUNTIME] u64 shift count out of range [0, 63]")),
)


COMPOUND_ASSIGN_RUNS = (
    Run("compound-assign-eval-order-and-ops", "i32·u64·f64 복합 대입 연산자와 우변 평가 순서",
        "docs/04-dual-execution.md#41-overall-architecture",
        r'''module comp;
fn delta(label: str, n: i32) -> i32 { trace::audit(label); n }
fn u64delta(label: str, n: u64) -> u64 { trace::audit(label); n }
fn main() {
    var x: i32 = 10;
    x += delta("add", 5);
    x -= delta("sub", 3);
    x *= delta("mul", 4);
    x /= delta("div", 6);
    x %= delta("rem", 5);
    io::println(x);
    var u: u64 = 1;
    u <<= 63;
    u >>= 60;
    u |= u64delta("or", 3);
    u &= 10;
    u ^= 15;
    io::println(u);
    var f: f64 = 1.5;
    f += 2.5;
    f *= 2.0;
    f -= 1.0;
    f /= 3.5;
    io::println(f);
}
''', 0, lines("audit:add", "audit:sub", "audit:mul", "audit:div", "audit:rem", "3", "audit:or", "5", "2")),
    Run("compound-assign-overflow-trap", "복합 대입 += 넘침을 정확한 위치에서 잡는다",
        "compiler/prototype/i32.cpp",
        'module covf;\nfn main() {\n    var x: i32 = 2147483647;\n    x += 1;\n}\n',
        1, lines("$SRC:4:7: [E_RUNTIME] i32 overflow in `+`")),
    Run("compound-assign-div-zero-trap", "복합 대입 /= 0 나눗셈을 정확한 위치에서 잡는다",
        "compiler/prototype/i32.cpp",
        'module cdiv;\nfn main() {\n    var x: u64 = 9;\n    var z: u64 = 0;\n    x /= z;\n}\n',
        1, lines("$SRC:5:7: [E_RUNTIME] u64 division by zero")),
    Run("compound-assign-shift-oob-trap", "복합 대입 <<= 범위 밖 시프트 횟수를 잡는다",
        "compiler/prototype/i32.cpp",
        'module csh;\nfn main() {\n    var x: u32 = 1;\n    var s: u32 = 32;\n    x <<= s;\n}\n',
        1, lines("$SRC:5:7: [E_RUNTIME] u32 shift count out of range [0, 31]")),
)


F32_RUNS = (
    Run("f32-rounding-negative-zero-and-units", "binary32 정밀도 반올림, 음의 영 0 표기, f32 단위 산술",
        "compiler/prototype/scalar_io.cpp",
        r'''module f32ops;
fn main() {
    let exact: f32 = 16777216.0;
    io::println(exact + 1.0);
    io::println(exact + 2.0);
    let nz: f32 = -0.0;
    let pz: f32 = 0.0 * -1.0;
    io::println(nz);
    io::println(pz);
    let a: f32[mg] = 1.5[mg];
    let b: f32[mg] = 2.5[mg];
    io::println(a + b);
}
''', 0, lines("16777216", "16777218", "0", "0", "4 mg")),
    Run("f32-zero-div-zero-trap", "f32 0.0 / 0.0은 NaN 대신 0 나눗셈으로 멈춘다",
        "spec/diagnostics.md:20",
        'module m;\nfn main() {\n    let a: f32 = 0.0; let b: f32 = 0.0;\n    io::println("before");\n    io::println(a / b);\n}\n',
        1, lines("before", "$SRC:5:19: [E_RUNTIME] division by zero")),
    Run("f32-overflow-trap", "f32 유한 범위 초과 곱셈은 넘침으로 멈춘다",
        "spec/diagnostics.md:20",
        'module m;\nfn main() {\n    let a: f32 = 1e30;\n    io::println("before");\n    io::println(a * a);\n}\n',
        1, lines("before", "$SRC:5:19: [E_RUNTIME] numeric overflow: the result of `*` is not a finite f32")),
    Run("f32-literal-overflow-trap", "f32 표현 범위 밖 리터럴 1e40은 실행 시 멈춘다",
        "spec/diagnostics.md:20",
        'module m;\nfn main() {\n    io::println("before");\n    let a: f32 = 1e40;\n    io::println(a);\n}\n',
        1, lines("before", "$SRC:4:18: [E_RUNTIME] numeric overflow: the numeric literal is not a finite f32")),
)


DURATION_RUNS = (
    Run("duration-nearest-halfway-and-bounds", "Duration::from_secs_f64 정확한 1회 반올림(0, 0.5, 5e-10, 1.5e-9, 큰 초)",
        "compiler/prototype/duration.hpp",
        r'''module dur;
fn main() {
    io::println(Duration::from_secs_f64(0.0, round: Nearest));
    io::println(Duration::from_secs_f64(-0.0, round: Nearest));
    io::println(Duration::from_secs_f64(0.5, round: Nearest));
    io::println(Duration::from_secs_f64(-0.5, round: Nearest));
    io::println(Duration::from_secs_f64(1e-10, round: Nearest));
    io::println(Duration::from_secs_f64(5e-10, round: Nearest));
    io::println(Duration::from_secs_f64(-5e-10, round: Nearest));
    io::println(Duration::from_secs_f64(1.5e-9, round: Nearest));
    io::println(Duration::from_secs_f64(-1.5e-9, round: Nearest));
    io::println(Duration::from_secs_f64(1e-30, round: Nearest));
    io::println(Duration::from_secs_f64(9223372036.0, round: Nearest));
    io::println(Duration::from_secs_f64(-9223372036.0, round: Nearest));
}
''', 0, lines("0 ns", "0 ns", "500000000 ns", "-500000000 ns", "0 ns", "1 ns", "-1 ns", "1 ns", "-1 ns", "0 ns",
              "9223372036000000000 ns", "-9223372036000000000 ns")),
    Run("duration-non-finite-trap", "Duration::from_secs_f64는 NaN을 거부한다",
        "compiler/prototype/duration.hpp",
        'module m;\nfn main() {\n    io::println("before");\n'
        '    io::println(Duration::from_secs_f64(f64::NAN, round: Nearest));\n}\n',
        1, lines("before", "$SRC:4:17: [E_RUNTIME] Duration conversion requires finite seconds")),
    Run("duration-overflow-pos-trap", "Duration::from_secs_f64 양수 범위 초과를 거부한다",
        "compiler/prototype/duration.hpp",
        'module m;\nfn main() {\n    io::println("before");\n'
        '    io::println(Duration::from_secs_f64(1e12, round: Nearest));\n}\n',
        1, lines("before", "$SRC:4:17: [E_RUNTIME] Duration conversion is outside the signed 64-bit nanosecond range")),
    Run("duration-overflow-neg-trap", "Duration::from_secs_f64 음수 범위 초과를 거부한다",
        "compiler/prototype/duration.hpp",
        'module m;\nfn main() {\n    io::println("before");\n'
        '    io::println(Duration::from_secs_f64(-1e12, round: Nearest));\n}\n',
        1, lines("before", "$SRC:4:17: [E_RUNTIME] Duration conversion is outside the signed 64-bit nanosecond range")),
)


SUPERVISE_RUNS = (
    Run("supervise-recovery-exhaust-and-window-reset", "task::supervise 재시도 복구, 한도 소진, 창 재설정과 RAII 해제·콜백 순서(다섯 순서 모두)",
        "docs/03-safety.md §3.10 (#18)",
        r'''module sup;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
fn on_fail(attempt: i32) { trace::audit(f"fail-{attempt}@{time::now()}"); }
async fn recover(c: AtomicI32) {
    let n = c.load() + 1;
    c.store(n);
    let g = Guard { label: f"g-{n}" };
    time::sleep_until(time::now() + 2).await;
    if n < 3 { assert(false); }
    io::println(f"ok@{time::now()}");
}
async fn exhaust(c: AtomicI32) {
    let n = c.load() + 1;
    c.store(n);
    time::sleep_until(time::now() + 1).await;
    assert(false);
}
async fn spaced(c: AtomicI32) {
    let n = c.load() + 1;
    c.store(n);
    time::sleep_until(time::now() + 12).await;
    if n < 3 { assert(false); }
    io::println(f"spaced@{time::now()}");
}
async fn main() {
    let c1 = AtomicI32::new(0);
    io::println(task::supervise(2, 10, recover(c1), on_fail).await);
    let c2 = AtomicI32::new(0);
    io::println(task::supervise(1, 10, exhaust(c2), on_fail).await);
    let c3 = AtomicI32::new(0);
    io::println(task::supervise(1, 10, spaced(c3), on_fail).await);
}
''', 0, lines("audit:fail-1@2", "audit:g-1", "audit:fail-2@4", "audit:g-2", "ok@6", "audit:g-3", "true",
              "audit:fail-1@7", "audit:fail-2@8", "false", "audit:fail-1@20", "audit:fail-2@32",
              "spaced@44", "true"), ORDERS),
    Run("supervise-negative-restarts-trap", "task::supervise 음수 max_restarts는 실행 시 멈춘다",
        "docs/03-safety.md §3.10 (#18)",
        'module m;\nfn on_fail(a: i32) {}\nasync fn child() {}\n'
        'async fn main() {\n    io::println("before");\n'
        '    io::println(task::supervise(-1, 10, child(), on_fail).await);\n}\n',
        1, lines("before", "$SRC:6:17: [E_RUNTIME] supervisor max_restarts must be non-negative"), ORDERS),
    Run("supervise-negative-window-trap", "task::supervise 음수 within_ticks는 실행 시 멈춘다",
        "docs/03-safety.md §3.10 (#18)",
        'module m;\nfn on_fail(a: i32) {}\nasync fn child() {}\n'
        'async fn main() {\n    io::println("before");\n'
        '    io::println(task::supervise(1, -1, child(), on_fail).await);\n}\n',
        1, lines("before", "$SRC:6:17: [E_RUNTIME] supervisor within_ticks must be non-negative"), ORDERS),
)


# ===== 표 등록부 ============================================================================================
# 시험 메서드 이름 → 그 메서드가 실행하는 사례 표.
#   test_case_tables_are_registered  모듈의 사례 표는 모두 정확히 한 번 여기에 있고, 여기의 이름은 모두 unittest가 수집하는
#                                    시험 메서드다(새 TestLoader의 getTestCaseNames. -k 실행 필터를 받지 않는다).
#   row·exact·tearDown               실행 시점에 센다. 행마다 (순서 × 엔진 × 두 스트림 방식) 수만큼 정확 대조를 했는지 그
#                                    행의 끝에서 보고, 시험 메서드가 끝나면 등록한 표의 행이 모두 차례대로 대조됐는지 본다.
# i32 오라클 격자(i32_cases)는 표가 아니라 규칙으로 만든 입력이며 test_tables_are_well_formed가 그 건수를 고정한다.
SUITES = {
    "test_i32_literal_diagnostics_and_folding": (I32_LITERAL_RUNS, I32_FOLD_RUNS),
    "test_f64_shortest_round_trip_notation": (F64_ROWS,),
    "test_task_scenarios_under_every_schedule": (TASK_RUNS,),
    "test_drop_order_contracts_units_and_coordinates": (SCALAR_RUNS,),
    "test_cell_values_and_shared_loans": (CELL_RUNS,),
    "test_local_move_closures": (CLOSURE_RUNS,),
    "test_small_unsigned_in_every_engine": (UNSIGNED_RUNS,),
    "test_block_constants_and_u32_in_every_engine": (CONST_RUNS,),
    "test_signed_i64_in_every_engine": (I64_RUNS,),
    "test_checked_results_in_every_engine": (RESULT_RUNS,),
    "test_i64_arithmetic_shifts_and_traps_in_every_engine": (I64_ARITH_RUNS,),
    "test_u32_u64_arithmetic_and_shifts_in_every_engine": (U32_U64_SHIFT_RUNS,),
    "test_compound_assignments_in_every_engine": (COMPOUND_ASSIGN_RUNS,),
    "test_f32_boundaries_and_traps_in_every_engine": (F32_RUNS,),
    "test_duration_rounding_and_traps_in_every_engine": (DURATION_RUNS,),
    "test_supervisor_scenarios_under_every_schedule": (SUPERVISE_RUNS,),
    "test_recursion_depth_boundaries": (DEPTH_RUNS,),
    "test_unboxed_raii_drop_order_and_unwind_parity": (RAII_PARITY_RUNS,),
    "test_text_length_and_content_boundaries": (TEXT_RUNS,),
}


def case_tables():
    """모듈 전역의 사례 표(비어 있지 않고 원소가 모두 Run 또는 F64인 튜플)를 이름과 함께 돌려준다."""
    return {name: value for name, value in globals().items()
            if isinstance(value, tuple) and value and all(isinstance(item, (Run, F64)) for item in value)}


def all_runs():
    """등록부의 모든 Run 사례다(등록 순서)."""
    return tuple(case for tables in SUITES.values() for table in tables for case in table if isinstance(case, Run))


class EngineParity(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="salus parity ")
        self.addCleanup(scratch.cleanup)
        self.dir = Path(scratch.name)
        self.compared, self.entered, self.verified = 0, 0, []  # 실행 계수(row·exact·tearDown)

    # ----- 실행 계수: 표의 각 행을 실제로 대조했는지 실행 시점에 센다 -----
    def tearDown(self):
        # 실패한 행이 있으면(failfast로 멈춘 경우 포함) 그 실패가 원인이므로 다시 세지 않는다. 행에 들어가기 전의 공용
        # 준비는 shared로 감싸므로 그 실패도 같다(i32 오라클은 SUITES에 없어 이 검사가 빈 목록끼리 비교한다).
        if self.entered == len(self.verified):
            want = [case.id for table in SUITES.get(self._testMethodName, ()) for case in table]
            self.assertEqual(self.verified, want, "등록한 표의 행을 모두 정확 대조하지 않았다")

    @contextlib.contextmanager
    def row(self, case, need, **params):
        """사례 한 행을 subTest로 감싼다. 본문이 실패 없이 끝나면 그 안의 정확 대조(exact) 횟수가 need(1 이상)와 같은지
        보고 그 행을 대조한 것으로 적는다. params(basis·expr)는 실패 메시지에 붙는다."""
        self.entered += 1
        with self.subTest(case.id, pins=case.pins, **params):
            start = self.compared
            yield
            done = self.compared - start
            self.assertTrue(need >= 1 and done == need, f"정확 대조 {done}회, 기대 {need}회(1회 이상)")
            self.verified.append(case.id)

    @contextlib.contextmanager
    def shared(self):
        """행에 들어가기 전의 공용 준비(f64 표의 check·빌드·실행)를 감싼다. 행처럼 entered를 하나 올리고 예외 없이 끝나면
        되돌린다. 준비가 실패하면 entered가 verified보다 커서 tearDown이 그 실패를 표 미실행으로 한 번 더 세지 않는다."""
        self.entered += 1
        yield
        self.entered -= 1

    def exact(self, got, want, msg=None):
        """엔진 출력의 정확 대조다. row가 행마다 횟수를 센다."""
        self.assertEqual(got, want, msg)
        self.compared += 1

    def call(self, argv, stdin=b"", merged=False, env=None):
        run_env = {**os.environ, **env} if env else None
        if merged:
            r = subprocess.run([str(a) for a in argv], input=stdin, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT, env=run_env, timeout=60)
            return r.returncode, r.stdout.decode("utf-8")
        r = subprocess.run([str(a) for a in argv], input=stdin, capture_output=True, env=run_env, timeout=60)
        return r.returncode, r.stdout.decode("utf-8"), r.stderr.decode("utf-8")

    def prepare(self, name, source, extra_build_flags=()):
        """소스를 쓰고 check가 조용히 통과하는지, 네이티브 빌드가 성공하는지 확인한 뒤 (소스, 실행 파일)을 준다."""
        src = self.dir / f"{name}.sal"
        src.write_text(source, encoding="utf-8")
        self.assertEqual(self.call([BINARY, "check", src]), (0, "", ""), name)
        exe = self.dir / f"{name}-exe"
        self.assertEqual(self.call([BINARY, "build", *extra_build_flags, "-o", exe, src]), (0, "", ""), name)
        return src, exe

    def execute(self, engine, src, exe, order=None, stdin=b"", merged=False, native_env=None):
        argv = {"ast": [BINARY, "run", "--engine", "ast"], "mir": [BINARY, "run", "--engine", "mir"], "native": [exe]}[engine]
        argv = argv + (["--schedule", order] if order else []) + ([] if engine == "native" else [src])
        return self.call(argv, stdin, merged, env=(native_env if engine == "native" else None))

    def check_runs(self, native_env=None):
        """등록부가 이 시험 메서드에 준 표를 모두 실행한다. 행마다 (순서 × 엔진)마다 따로 받은 두 스트림과 합친 스트림을
        한 번씩 정확 대조한다."""
        for case in (case for table in SUITES[self._testMethodName] for case in table):
            with self.row(case, len(case.orders or (None,)) * len(ENGINES) * 2, basis=case.basis):
                src, exe = self.prepare(case.id, case.source)
                variants = dict(case.variants)
                for order in case.orders or (None,):
                    events = variants.get(order, case.events)
                    text = lambda chosen: "".join(e + "\n" for e in chosen).replace("$SRC", str(src))
                    want = (case.code, text(e for e in events if not e.startswith(STDERR_PREFIXES)),
                            text(e for e in events if e.startswith(STDERR_PREFIXES)))
                    for engine in ENGINES:
                        self.exact(self.execute(engine, src, exe, order, case.stdin, native_env=native_env),
                                   want, f"{engine} {order}")
                        self.exact(self.execute(engine, src, exe, order, case.stdin, merged=True,
                                                native_env=native_env),
                                   (case.code, text(events)), f"{engine} {order} 2>&1")

    # ----- 표 자체의 점검: 이 표가 공허하게 통과하지 않도록 고정 자료의 일관성을 확인한다 -----
    def test_case_tables_are_registered(self):
        """정의만 하고 실행하지 않는 사례 표가 없다. 모듈의 사례 표는 SUITES에 정확히 한 번 등록되어 있고,
        SUITES의 모든 표는 모듈 전역 표이며, SUITES의 이름은 모두 이 클래스의 시험 메서드다."""
        tables = case_tables()
        registered = [table for tables_of in SUITES.values() for table in tables_of]
        for name, table in tables.items():
            with self.subTest(name):
                self.assertEqual(sum(table is t for t in registered), 1, "SUITES에 정확히 한 번 등록한다")
        self.assertEqual(len(registered), len(tables), "SUITES에 모듈 전역 사례 표가 아닌 것이 있다")
        self.assertLessEqual(set(SUITES), set(unittest.TestLoader().getTestCaseNames(type(self))),
                             "SUITES의 이름이 unittest가 수집하는 시험 메서드가 아니다")

    def test_tables_are_well_formed(self):
        ids = [case.id for case in all_runs()] + ["f64-" + row.id for row in F64_ROWS]
        self.assertEqual(len(ids), len(set(ids)))
        program = I32_PROGRAM.splitlines()
        for op, (row, col, symbol) in I32_SITES.items():
            self.assertEqual(program[row - 1][col - 1], symbol, op)
        for case in all_runs():
            self.assertTrue(set(dict(case.variants)) <= set(case.orders), case.id)
            self.assertEqual(case.code, int(any(e.startswith("$SRC:") for e in case.events)), case.id)
        cases = i32_cases()
        # 단항 14건 + 여섯 연산 × 196쌍. 실패 수는 손으로 센 값이다: `+` 34(양수 쪽 12, 음수 쪽 22), `-` 34,
        # `*` 87, `/` 15(0 나눗셈 14와 최솟값 / -1), `%` 15(0 나머지 14와 최솟값 % -1), 단항 1(최솟값).
        failing = sorted(c[0].split()[1] for c in cases if isinstance(c[2], tuple))
        self.assertEqual(len(cases), 14 + 6 * 196)
        self.assertEqual({op: failing.count(op) for op in set(failing)},
                         {"+": 34, "-": 34, "*": 87, "/": 15, "%": 15, "neg": 1})
        # 오라클 규칙 자체의 대표값: 0 방향 절삭 나눗셈/나머지, 최솟값 / -1, 최솟값 % -1, 정확히 맞는 최솟값.
        self.assertEqual((i32_oracle(-1, "/", 2), i32_oracle(-46341, "/", 2), i32_oracle(7, "/", -2)), ("0", "-23170", "-3"))
        self.assertEqual((i32_oracle(-1, "%", 2), i32_oracle(1, "%", -2), i32_oracle(-1, "%", -2)), ("-1", "1", "-1"))
        self.assertEqual(i32_oracle(-2147483648, "/", -1), ("fail", "i32 overflow in `/`"))
        self.assertEqual(i32_oracle(-2147483648, "%", -1), ("fail", "i32 overflow in `%`"))
        self.assertEqual(i32_oracle(-1073741824, "*", 2), "-2147483648")
        self.assertEqual(i32_oracle(-2147483648, "neg", None), ("fail", "i32 overflow in `-`"))

    # ----- i32 -----
    def test_i32_oracle_grid_in_every_engine(self):
        src, exe = self.prepare("i32-oracle", I32_PROGRAM)
        cases = i32_cases()
        passing = [c for c in cases if not isinstance(c[2], tuple)]
        # 성공 사례는 한 입력으로 모아 엔진마다 한 번 실행한다. 출력은 사례마다 되풀이 줄과 결과 줄이다.
        stdin = "".join(line for line, _, _ in passing).encode()
        want = (0, "".join(f"{echo}\n{result}\n" for _, echo, result in passing), "")
        for engine in ENGINES:
            with self.subTest("i32-passing", engine=engine, cases=len(passing)):
                self.assertEqual(self.execute(engine, src, exe, stdin=stdin), want)
        # 실패 사례는 하나씩 실행한다. 뒤에 붙인 사례는 실행되지 않아야 한다.
        for line, echo, (_, message) in (c for c in cases if isinstance(c[2], tuple)):
            op = line.split()[1]
            row, col, _ = I32_SITES[op]
            want = (1, echo + "\n", f"{src}:{row}:{col}: [E_RUNTIME] {message}\n")
            for engine in ENGINES:
                with self.subTest("i32-failing", case=line.strip(), engine=engine):
                    self.assertEqual(self.execute(engine, src, exe, stdin=(line + I32_SENTINEL).encode()), want)

    def test_i32_literal_diagnostics_and_folding(self):
        self.check_runs()

    # ----- f64 -----
    def test_f64_shortest_round_trip_notation(self):
        # F64_PROGRAM은 F64_ROWS의 행 순서대로 두 줄씩 출력한다. 한 번 빌드해 엔진마다 한 번 실행하고 행마다 나눠 대조한다.
        with self.shared():
            src, exe = self.prepare("f64-notation", F64_PROGRAM)
            outputs = {engine: self.execute(engine, src, exe) for engine in ENGINES}
        for i, row in enumerate(F64_ROWS):
            with self.row(row, len(ENGINES), expr=row.expr):
                for engine in ENGINES:
                    self.exact(outputs[engine][1].split("\n")[2 * i:2 * i + 2], [row.text, row.text], engine)
        # 행 대조가 보지 않는 나머지(종료 코드, stderr, 행 밖에 더 나온 줄, 잘린 출력, 마지막 개행)만 본다. 줄 내용은 위의
        # 행 대조가 정하므로 되풀이하지 않는다(한 줄이 틀리면 그 행 하나로만 보고된다).
        for engine in ENGINES:
            with self.subTest("f64-whole", engine=engine):
                code, stdout, stderr = outputs[engine]
                self.assertEqual((code, stderr, stdout.count("\n"), stdout.endswith("\n")),
                                 (0, "", 2 * len(F64_ROWS), True), "(종료 코드, stderr, 줄 수, 마지막 개행)")

    # ----- 태스크·소유권·계약·단위·재귀·문자열 -----
    def test_task_scenarios_under_every_schedule(self):
        self.check_runs()

    def test_drop_order_contracts_units_and_coordinates(self):
        self.check_runs()

    def test_cell_values_and_shared_loans(self):
        self.check_runs()

    def test_local_move_closures(self):
        self.check_runs()

    def test_small_unsigned_in_every_engine(self):
        self.check_runs()

    def test_block_constants_and_u32_in_every_engine(self):
        self.check_runs()

    def test_signed_i64_in_every_engine(self):
        self.check_runs()

    def test_checked_results_in_every_engine(self):
        self.check_runs()

    def test_i64_arithmetic_shifts_and_traps_in_every_engine(self):
        self.check_runs()

    def test_u32_u64_arithmetic_and_shifts_in_every_engine(self):
        self.check_runs()

    def test_compound_assignments_in_every_engine(self):
        self.check_runs()

    def test_f32_boundaries_and_traps_in_every_engine(self):
        self.check_runs()

    def test_duration_rounding_and_traps_in_every_engine(self):
        self.check_runs()

    def test_supervisor_scenarios_under_every_schedule(self):
        self.check_runs()

    def test_recursion_depth_boundaries(self):
        self.check_runs(native_env={"SALUS_CALL_LIMIT": "256"})

    def test_unboxed_raii_drop_order_and_unwind_parity(self):
        self.check_runs()
        # Verify unboxed RAII cases also run identically under --release and --sanitize-native, and double-panic aborts.
        extra_flags = ["--release"]
        if (BINARY.parent / "libsalus_rt_sanitized.a").is_file():
            extra_flags.append("--sanitize-native")
        for case in RAII_PARITY_RUNS:
            for flag in extra_flags:
                with self.subTest(case=case.id, flag=flag):
                    src, exe = self.prepare(f"{case.id}-{flag.strip('-')}", case.source, (flag,))
                    for order in case.orders or (None,):
                        events = dict(case.variants).get(order, case.events)
                        text = lambda chosen: "".join(e + "\n" for e in chosen).replace("$SRC", str(src))
                        want_stdout = text(e for e in events if not e.startswith(STDERR_PREFIXES))
                        want_stderr = text(e for e in events if e.startswith(STDERR_PREFIXES))
                        code, out, err = self.execute("native", src, exe, order, case.stdin)
                        self.assertEqual(code, case.code)
                        self.assertEqual(out, want_stdout)
                        if flag == "--release" and "$SRC:" in "".join(events):
                            self.assertIn(want_stderr.replace(str(src), src.name), err)
                        else:
                            self.assertEqual(err, want_stderr)

        dbl_src = GUARDS + '''
struct DoubleBomb {
    label: str;
    ~DoubleBomb() { trace::audit(self.label); assert(false); }
}
fn main() {
    let first = DoubleBomb { label: "first" };
    let second = DoubleBomb { label: "second" };
    assert(false);
}
'''
        _, dbl_exe = self.prepare("raii-double-panic", dbl_src)
        code, out, err = self.call([dbl_exe])
        self.assertEqual((code, out), (1, ""))
        self.assertIn("audit:second\n", err)
        self.assertIn("[E_RUNTIME] double panic while unwinding: assertion failed\n", err)

    def test_native_exceeds_interpreter_call_limit_and_guards_stack(self):
        scalar_src = '''module deep;
fn count(n: i32) -> i32 { if n == 0 { 0 } else { 1 + count(n - 1) } }
fn main() { io::println(count(1000)); }
'''
        _, scalar_exe = self.prepare("native-deep-scalar", scalar_src)
        self.assertEqual(self.call([scalar_exe]), (0, "1000\n", ""))

        raii_src = GUARDS + '''fn dive(n: i32) -> i32 {
    let g = make("d");
    if n == 0 { 0 } else { 1 + dive(n - 1) }
}
fn main() { io::println(dive(500)); }
'''
        _, raii_exe = self.prepare("native-deep-raii", raii_src)
        code, out, err = self.call([raii_exe])
        self.assertEqual((code, out), (0, "500\n"))
        self.assertEqual(err.count("audit:d\n"), 501)

        inf_src = GUARDS + '''fn dive_inf(n: i32) -> i32 {
    let g = Guard { label: "live" };
    if n == -1 { 0 } else { 1 + dive_inf(n + 1) }
}
fn main() { io::println(dive_inf(0)); }
'''
        inf_path, inf_exe = self.prepare("native-inf-guard", inf_src)
        code, out, err = self.call([inf_exe])
        self.assertEqual((code, out), (1, ""))
        self.assertIn("audit:live\n", err)
        self.assertIn(f"{inf_path}:{_line_col(inf_src, 'dive_inf(n + 1)')}: [E_RUNTIME] stack overflow: call stack guard exceeded in `dive_inf`\n", err)

    def test_text_length_and_content_boundaries(self):
        self.check_runs()


if __name__ == "__main__":
    # 첫 인수가 있는 파일이면 컴파일러 경로다. 그 밖의 인수(시험 이름·-k 등)는 unittest에 그대로 넘긴다. 첫 인수가 옵션이
    # 아니고 경로 구분자가 들었는데 파일이 아니면 시험 이름으로 넘기지 않고(unittest의 AttributeError 대신) 이유를 말하고 멈춘다.
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        BINARY = Path(sys.argv.pop(1)).resolve()
    elif len(sys.argv) > 1 and not sys.argv[1].startswith("-") and "/" in sys.argv[1]:
        sys.exit(f"컴파일러 실행 파일이 아니다(없거나 디렉터리다): {sys.argv[1]}")
    unittest.main(verbosity=2)
