"""정적·실행 진단 카탈로그.

사례마다 입력(소스·추가 파일·인수·stdin)과 정확한 종료 코드·stdout·stderr를 고정한다. 기대값은 현재 컴파일러에서
확인한 뒤 문서와 대조해 손으로 적은 리터럴이다. 진단 문구·행·열이 바뀌면 해당 사례가 실패한다.

- 정적 진단(STATIC)은 `check`, `run`, `run --engine mir`, `build`에서 같은 결과를 내야 하고, 실패한 빌드는
  산출물을 남기지 않아야 한다(docs/08-roadmap.md:514 "모든 함수의 정적 검사가 끝나야 run이 출력을 시작한다").
- 실행 진단(RUNTIME)은 AST(`run`), MIR(`run --engine mir`), 네이티브(`build` 뒤 실행)에서 같은 결과를 내야 하고,
  `check`는 출력 없이 통과해야 한다(spec/diagnostics.md:20).
- 자리표시자: `$SRC`는 시작 파일의 절대 경로, `$DIR`은 사례 디렉터리의 절대 경로다. 실행마다 바뀌는 것은 이 둘뿐이다.
- 메타 시험은 spec/diagnostics.md의 표, 컴파일러 소스의 "E_…" 리터럴, 이 카탈로그가 다루는 코드가 서로 맞는지 본다.

실행: python3 -IB tests/prototype/test_diagnostics_catalog.py [컴파일러 경로]
"""
import contextlib
from hashlib import sha256
import importlib.util
import json
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import NamedTuple, Tuple, Union

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
Outcome = Tuple[int, str, str]  # (종료 코드, stdout, stderr)
STATIC = ("check", "run", "run --engine mir", "build")
RUNTIME = ("run", "run --engine mir", "native")  # check는 조용히 통과해야 한다.
PROJECT = ("project --check", "check")


class Case(NamedTuple):
    id: str                      # 진단코드-짧은 이름. 실패 메시지에 나온다. 성공 사례는 OK-로 시작한다.
    pins: str                    # 무엇을 고정하는가
    basis: str                   # 근거 문서 절 또는 소스 위치
    source: Union[str, bytes, None]  # 시작 파일의 내용. None이면 시작 파일을 만들지 않는다.
    expect: Outcome              # commands 모두에서 같아야 하는 결과
    commands: Tuple[str, ...] = STATIC
    files: Tuple[Tuple[str, str], ...] = ()  # 사례 디렉터리에 함께 둘 (상대 경로, 내용)
    name: str = "main.sal"       # 시작 파일 이름
    stdin: bytes = b""
    path_arg: bool = True        # 명령 끝에 시작 파일 경로를 붙인다(False면 명령만 실행한다).
    mir: Tuple[Tuple[str, str], ...] = ()  # MIR_CASES에서만: 이 행이 맡는 (MIR switch 대상, "열거값 …")


def in_main(body):
    """`module m;`과 `fn main() {`로 감싼다. body의 첫 줄은 3행이다."""
    return "module m;\nfn main() {\n" + body + "\n}\n"


GUARD = "module m;\nstruct G { label: str; ~G() { trace::audit(self.label); } }\n"  # 소멸자가 있는 이동 전용 구조체(2행)


def fan_out(count):
    """시작 소스 app.sal이 lib/m0 … lib/m{count-1}을 하나씩 가져온다(import는 2행부터). 한도 경계 사례에 쓴다."""
    source = "module app;\n" + "".join(f"import lib.m{i};\n" for i in range(count)) + "fn main() {}\n"
    files = tuple((f"lib/m{i}.sal", f"module lib.m{i};\nexport fn f() {{}}\n") for i in range(count))
    return source, files


# ----- E_SYNTAX: 렉서 --------------------------------------------------------------------------------

LEXER_CASES = (
    Case("E_SYNTAX-empty-file", "빈 파일은 1:1에서 module 선언이 없다고 보고한다",
         "compiler/prototype/parse.cpp:704; spec/grammar.ebnf (file = module_decl ...)", "",
         (1, "", "$SRC:1:1: [E_SYNTAX] a Salus source file must begin with 'module <name>;', e.g. module clinic.dosing;\n")),
    Case("E_SYNTAX-trivia-only", "공백·주석만 있는 파일은 그 뒤 입력 끝(3:1)을 가리킨다",
         "compiler/prototype/parse.cpp:704", "  \n// note\n",
         (1, "", "$SRC:3:1: [E_SYNTAX] a Salus source file must begin with 'module <name>;', e.g. module clinic.dosing;\n")),
    Case("E_SYNTAX-missing-module", "module 선언 없이 함수로 시작하면 첫 토큰 위치에서 거부한다",
         "compiler/prototype/parse.cpp:704", "fn main() {}\n",
         (1, "", "$SRC:1:1: [E_SYNTAX] a Salus source file must begin with 'module <name>;', e.g. module clinic.dosing;\n")),
    Case("E_SYNTAX-no-function", "함수가 하나도 없는 모듈은 입력 끝에서 거부한다",
         "compiler/prototype/parse.cpp:724", "module m;\n",
         (1, "", "$SRC:2:1: [E_SYNTAX] expected at least one function declaration ('fn name() { ... }')\n")),
    Case("E_SYNTAX-leading-bom", "맨 앞의 UTF-8 BOM은 건너뛰며 열 번호에 세지 않는다(';'은 BOM 뒤 31번째 문자)",
         "compiler/prototype/parse.cpp:245", "﻿module m; fn main() { let x = ; }",
         (1, "", "$SRC:1:31: [E_SYNTAX] expected an expression, found ';'\n")),
    Case("E_SYNTAX-inner-bom", "파일 중간의 BOM(U+FEFF)은 비ASCII 문자로 거부한다",
         "compiler/prototype/parse.cpp:352", "module m;\n﻿fn main() {}\n",
         (1, "", "$SRC:2:1: [E_SYNTAX] non-ASCII character outside a string literal or comment; "
                 "only ASCII identifiers and operators are allowed\n")),
    Case("E_SYNTAX-non-ascii-identifier", "식별자는 ASCII로 한정한다. 'ö'의 열(2:6)을 가리킨다",
         "docs/08-roadmap.md:514 (식별자는 ASCII로 한정한다); compiler/prototype/parse.cpp:352",
         "module m;\nfn größe() {}\n",
         (1, "", "$SRC:2:6: [E_SYNTAX] non-ASCII character outside a string literal or comment; "
                 "only ASCII identifiers and operators are allowed\n")),
    Case("E_SYNTAX-control-character", "소스의 제어 문자(BEL)를 그 위치에서 거부한다",
         "compiler/prototype/parse.cpp:356", in_main("let x = 1;\x07"),
         (1, "", "$SRC:3:11: [E_SYNTAX] unexpected control character in source; remove it\n")),
    Case("E_SYNTAX-unexpected-character", "문법에 없는 ASCII 문자 '@'를 이름 붙여 거부한다",
         "compiler/prototype/parse.cpp:358", in_main("let x = 1 @ 2;"),
         (1, "", "$SRC:3:11: [E_SYNTAX] unexpected character '@'; it is not part of the supported Salus syntax\n")),
    Case("E_SYNTAX-unterminated-string", "닫히지 않은 문자열은 여는 따옴표 위치를 가리킨다",
         "compiler/prototype/parse.cpp:528", in_main('io::println("abc);'),
         (1, "", "$SRC:3:13: [E_SYNTAX] unterminated string literal; add a closing '\"'\n")),
    Case("E_SYNTAX-unterminated-format", "닫히지 않은 f-문자열은 앞의 f 위치를 가리킨다",
         "compiler/prototype/parse.cpp:369", 'module m;\nfn main() { io::println(f"abc',
         (1, "", "$SRC:2:25: [E_SYNTAX] unterminated format string; add a closing '\"'\n")),
    Case("E_SYNTAX-unterminated-block-comment", "중첩 블록 주석이 닫히지 않으면 바깥 주석의 시작을 가리킨다",
         "spec/grammar.ebnf:248 (중첩을 허용하는 블록 주석); compiler/prototype/parse.cpp:457",
         "module m;\nfn main() {}\n/* outer /* inner */\n",
         (1, "", "$SRC:3:1: [E_SYNTAX] unterminated block comment; close it with '*/'\n")),
    Case("E_SYNTAX-nesting-limit", "괄호 200겹(리터럴 포함 깊이 201)은 한도를 넘는다. 가장 안쪽 리터럴(3:209)을 가리킨다",
         "compiler/prototype/parse.cpp:142 (kMaxNesting = 200), :1029",
         in_main("let x = " + "(" * 200 + "1" + ")" * 200 + ";"),
         (1, "", "$SRC:3:209: [E_SYNTAX] expression nesting is too deep; split it into smaller 'let' bindings\n")),
    Case("OK-nesting-below-limit", "괄호 199겹은 한도 안이라 모든 명령이 출력 없이 성공한다(위 사례와 경계를 이룬다)",
         "compiler/prototype/parse.cpp:142", in_main("let x = " + "(" * 199 + "1" + ")" * 199 + ";"),
         (0, "", "")),
    Case("E_SYNTAX-number-decimal-point", "소수점 뒤 숫자가 없는 수 리터럴",
         "spec/grammar.ebnf (FLOAT = DIGITS \".\" DIGITS); compiler/prototype/parse.cpp:497", in_main("let x = 1.;"),
         (1, "", "$SRC:3:11: [E_SYNTAX] malformed numeric literal: expected digits after the decimal point, e.g. 1.0\n")),
    Case("E_SYNTAX-number-exponent", "지수 숫자가 없는 수 리터럴",
         "compiler/prototype/parse.cpp:505", in_main("let x = 1e;"),
         (1, "", "$SRC:3:11: [E_SYNTAX] malformed numeric literal: the exponent needs digits, e.g. 1.5e3 or 2E-4\n")),
    Case("E_SYNTAX-number-suffix", "수 뒤에 붙은 접미사를 거부하고 단위 표기를 안내한다",
         "compiler/prototype/parse.cpp:512", in_main("let x = 12abc;"),
         (1, "", "$SRC:3:11: [E_SYNTAX] malformed numeric literal: unexpected character after the number (numeric "
                 "suffixes and exponent separators are not supported; attach units as 5.0[mg])\n")),
    Case("E_SYNTAX-number-two-points", "소수점이 두 개인 수는 두 번째 점을 가리킨다",
         "compiler/prototype/parse.cpp:517", in_main("let x = 1.2.3;"),
         (1, "", "$SRC:3:12: [E_SYNTAX] malformed numeric literal: a number may contain only one decimal point\n")),
    Case("E_SYNTAX-empty-unicode-escape", "\\u{} 이스케이프는 16진 숫자가 1~6개여야 한다",
         "spec/grammar.ebnf (ESCAPE); compiler/prototype/parse.cpp:563", in_main(r'io::println("\u{}");'),
         (1, "", "$SRC:3:14: [E_SYNTAX] malformed unicode escape; write \\u{XXXX} with 1 to 6 hex digits\n")),
    Case("E_SYNTAX-surrogate-escape", "서로게이트 코드 포인트는 유니코드 스칼라 값이 아니다",
         "compiler/prototype/parse.cpp:580", in_main(r'io::println("\u{D800}");'),
         (1, "", "$SRC:3:14: [E_SYNTAX] invalid unicode escape: not a Unicode scalar value; use a code point up to "
                 "10FFFF outside the surrogate range\n")),
    Case("E_SYNTAX-unknown-escape", "지원하지 않는 이스케이프는 지원 목록을 보여 준다",
         "spec/grammar.ebnf (ESCAPE); compiler/prototype/parse.cpp:588", in_main(r'io::println("\q");'),
         (1, "", r"$SRC:3:14: [E_SYNTAX] unknown escape sequence; supported escapes are \n \t \r \0 \\ \" \' and "
                 r"\u{XXXX}" + "\n")),
    Case("E_SYNTAX-format-unmatched-brace", "f-문자열의 짝 없는 '}'",
         "spec/grammar.ebnf (FSTRING); compiler/prototype/parse.cpp:395", in_main('io::println(f"a } b");'),
         (1, "", "$SRC:3:17: [E_SYNTAX] unmatched '}' in format string; write '}}' for a literal brace\n")),
    Case("E_SYNTAX-format-empty-hole", "f-문자열의 빈 보간 '{}'",
         "compiler/prototype/parse.cpp:2684", in_main('io::println(f"a {} b");'),
         (1, "", "$SRC:3:18: [E_SYNTAX] empty interpolation '{}' in format string; put an expression inside or "
                 "write '{{' for a literal brace\n")),
    Case("OK-invalid-utf8-in-string", "결함 의심: 문자열 리터럴 안의 잘못된 UTF-8 바이트(0xFF)를 check가 받아들이고 세 엔진이 "
         "그 바이트를 그대로 출력한다. 로드맵은 UTF-8 문자열만 쓴다고 한다. 현재 동작을 고정한다",
         "docs/08-roadmap.md:514 (UTF-8 문자열); spec/grammar.ebnf:243 (STRING)",
         b'module m;\nfn main() {\nio::println("\xff");\n}\n', (0, "\udcff\n", ""), RUNTIME),
    Case("E_SYNTAX-cr-only-line-comment", "결함 의심: CR만 쓰는 줄 끝에서 '//' 주석이 LF가 나올 때까지 이어져 함수 선언을 "
         "삼킨다. 행도 LF로만 세어 1:32를 보고한다. 현재 동작을 고정한다",
         "spec/grammar.ebnf:248 (COMMENT = \"//\" 줄 끝까지); compiler/prototype/parse.cpp:443",
         b"module m;\r// note\rfn main() {}\r",
         (1, "", "$SRC:1:32: [E_SYNTAX] expected at least one function declaration ('fn name() { ... }')\n")),
    Case("OK-cr-only-whitespace", "CR 단독 줄 끝도 주석이 없으면 공백으로 읽어 정상 실행한다(위 결함 의심 사례의 대조군)",
         "compiler/prototype/parse.cpp:438", b"module m;\rfn main() { io::println(1); }\r", (0, "1\n", ""), RUNTIME),
)

# ----- E_SYNTAX: 파서 --------------------------------------------------------------------------------

PARSER_CASES = (
    Case("E_SYNTAX-reserved-keyword", "예약어를 변수 이름으로 쓰면 그 용도를 밝혀 거부한다",
         "spec/grammar.ebnf (KEYWORDS); compiler/prototype/parse.cpp:1117", "module m;\nfn main() { let match = 1; }\n",
         (1, "", "$SRC:2:17: [E_SYNTAX] 'match' is a reserved keyword and cannot be used as a variable name; "
                 "choose another name\n")),
    Case("E_SYNTAX-primitive-struct-name", "기본 타입 철자(i64)는 구조체 이름이 될 수 없다",
         "compiler/prototype/parse.cpp:1186", "module m;\nstruct i64 { x: i32; }\nfn main() {}\n",
         (1, "", "$SRC:2:8: [E_SYNTAX] 'i64' names a primitive type and cannot be used as a struct name; "
                 "choose another name\n")),
    Case("E_SYNTAX-generic-struct", "제네릭 구조체의 타입 매개변수 목록은 쉼표로 구분하고 '>'로 닫는다",
         "compiler/prototype/parse.cpp:1150", "module m;\nstruct Box<T U> { x: T; }\nfn main() {}\n",
         (1, "", "$SRC:2:14: [E_SYNTAX] expected '>' to close the struct type parameter list, found identifier 'U'\n")),
    Case("E_SYNTAX-tuple-struct", "튜플 구조체는 문법 초안에 있지만 시제품은 이름 있는 필드를 요구한다",
         "spec/grammar.ebnf (struct_decl 튜플 구조체); compiler/prototype/parse.cpp:1199",
         "module m;\nstruct Dose(f64);\nfn main() {}\n",
         (1, "", "$SRC:2:12: [E_SYNTAX] tuple structs are not supported; declare named fields as "
                 "'struct Dose { name: T; }'\n")),
    Case("E_SYNTAX-struct-method", "지원하는 수신자 문법을 검사한다",
         "compiler/prototype/parse.cpp (연관 함수 매개변수)", "module m;\nstruct S { x: i32; fn get(&&self) -> i32 { 1 } }\nfn main() {}\n",
         (1, "", "$SRC:2:27: [E_SYNTAX] a method receiver must be self, &self or &mut self\n")),
    Case("E_SYNTAX-field-default", "필드 기본값은 거부한다",
         "compiler/prototype/parse.cpp:1228", "module m;\nstruct S { x: i32 = 1; }\nfn main() {}\n",
         (1, "", "$SRC:2:19: [E_SYNTAX] default field values are not supported; initialise every field in the "
                 "struct literal\n")),
    Case("E_SYNTAX-second-destructor", "소멸자는 구조체마다 하나다. 두 번째 '~'를 가리킨다",
         "compiler/prototype/parse.cpp:1332", "module m;\nstruct S { ~S() {} ~S() {} }\nfn main() {}\n",
         (1, "", "$SRC:2:20: [E_SYNTAX] struct 'S' already has a destructor; a struct may declare at most one '~S()'\n")),
    Case("E_SYNTAX-destructor-name", "소멸자 이름은 구조체 이름과 같아야 한다",
         "compiler/prototype/parse.cpp:1339", "module m;\nstruct S { ~T() {} }\nfn main() {}\n",
         (1, "", "$SRC:2:13: [E_SYNTAX] destructor '~T' does not match struct 'S'; write '~S()'\n")),
    Case("E_SYNTAX-destructor-parameter", "소멸자는 매개변수를 받지 않는다",
         "spec/grammar.ebnf (dtor_decl = \"~\" IDENT \"(\" \")\"); compiler/prototype/parse.cpp:1346",
         "module m;\nstruct S { ~S(x: i32) {} }\nfn main() {}\n",
         (1, "", "$SRC:2:15: [E_SYNTAX] a destructor takes no parameters; 'self' is implicit\n")),
    Case("E_SYNTAX-slice-type", "슬라이스 타입 대신 고정 길이 배열을 안내한다",
         "compiler/prototype/parse.cpp:1591", "module m;\nfn f(x: [i32]) {}\nfn main() {}\n",
         (1, "", "$SRC:2:13: [E_SYNTAX] slice types are not supported in this prototype; write a fixed array type "
                 "such as [i32; 3]\n")),
    Case("E_SYNTAX-unit-on-u32", "단위 표기는 f64, i32와 i64에 붙는다",
         "compiler/prototype/parse.cpp:2051", "module m;\nfn f(x: u32[mg]) {}\nfn main() {}\n",
         (1, "", "$SRC:2:12: [E_SYNTAX] unit annotations in this prototype require f64[unit], f32[unit], i32[unit] or i64[unit]\n")),
    Case("E_SYNTAX-reserved-primitive-type", "예약된 기본 타입(i128)은 지원 타입 목록과 함께 거부한다",
         "spec/diagnostics.md (E_TYPE: 서로 다른 정수 폭은 기능 구현 뒤); compiler/prototype/parse.cpp:1665",
         "module m;\nfn f(x: i128) {}\nfn main() {}\n",
         (1, "", "$SRC:2:9: [E_SYNTAX] unsupported type 'i128'; supported types are i8, i16, i32, i32[unit], i64, u8, u16, u32, u64, usize, f64, f64[unit], &str, str, "
                 "String, void, bool, char, PatientId, Point3<Frame>, Affine<From,To>, Phi<str>, Channel<i32>, Range<i32>, "
                 "AtomicI32, [T; N] and struct names\n")),
    Case("E_SYNTAX-long-type-path", "타입 경로는 Type 또는 module::Type까지다",
         "compiler/prototype/parse.cpp:1692", "module m;\nfn f(x: a::b::C) {}\nfn main() {}\n",
         (1, "", "$SRC:2:13: [E_SYNTAX] a type path is written Type or module::Type; longer paths are not supported\n")),
    Case("E_TYPE-coordinate-frame", "좌표계 인자는 내장 좌표계나 선언한 마커다",
         "spec/diagnostics.md (E_SPACE: LPS·RAS); compiler/prototype/parse.cpp:1131",
         "module m;\nfn f(p: Point3<Xyz>) {}\nfn main() {}\n",
         (1, "", "$SRC:2:9: [E_TYPE] unknown coordinate frame `Xyz`; use Lps, Ras or a declared marker struct\n")),
    Case("E_SYNTAX-phi-element", "Phi<T>는 void를 감쌀 수 없다",
         "compiler/prototype/parse.cpp:2370", "module m;\nfn f(p: Phi<void>) {}\nfn main() {}\n",
         (1, "", "$SRC:2:13: [E_SYNTAX] Phi<T> cannot wrap void\n")),
    Case("E_SYNTAX-empty-unit", "빈 단위 괄호 '[]'는 여는 괄호를 가리키고 [1]을 안내한다",
         "compiler/prototype/parse.cpp:1732", in_main("let x = 1.0[];"),
         (1, "", "$SRC:3:12: [E_SYNTAX] empty unit '[]'; write a unit such as [mg], [mL/h] or [1]\n")),
    Case("E_SYNTAX-bracketed-unit-space", "대괄호 단위 이름 안의 공백([deg F])을 거부한다",
         "compiler/prototype/parse.cpp:1767", in_main("let x = 1.0[[deg F]];"),
         (1, "", "$SRC:3:18: [E_SYNTAX] expected ']' directly after '[deg'; a bracketed unit name is a single word "
                 "such as [degF] or [degR]\n")),
    Case("E_SYNTAX-chained-range", "범위 연산자는 연쇄할 수 없다. 두 번째 '..'을 가리킨다",
         "compiler/prototype/syntax.hpp:119 (결합성이 없다); compiler/prototype/parse.cpp:1836",
         in_main("for i in 0..1..2 {}"),
         (1, "", "$SRC:3:14: [E_SYNTAX] range operators cannot be chained; write a range with two i32 bounds\n")),
    Case("E_SYNTAX-chained-comparison", "비교 연산자는 연쇄할 수 없다",
         "compiler/prototype/parse.cpp:1883", in_main("let b = 1 < 2 < 3;"),
         (1, "", "$SRC:3:15: [E_SYNTAX] comparison operators cannot be chained; add parentheses, e.g. (a < b) == c\n")),
    Case("E_TYPE-for-await-producer", "비동기 반복은 공유 async next 메서드가 있는 소유 생산자를 요구한다",
         "compiler/prototype/engine.cpp", "module m;\nasync fn main() { for await x in 0..3 {} }\n",
         (1, "", "$SRC:2:35: [E_TYPE] `for await` needs a producer with `async fn next(&self) -> Option<T>`, "
                 "found Range<i32>\n")),
    Case("E_TYPE-break-value-outside-loop", "값 있는 break는 `loop` 안에서만 쓴다. `while`은 값을 내지 않는다",
         "compiler/prototype/engine.cpp (check_break)", in_main("while true { break 1; }"),
         (1, "", "$SRC:3:14: [E_TYPE] `break` with a value is only allowed inside `loop`; `while` and `for` produce no value\n")),
    Case("E_TYPE-remainder-operands", "`%`는 단위 없는 i8/i16/i32/i64/u32/u64/usize 정수 두 개에만 정의한다. f64는 거부한다",
         "compiler/prototype/engine.cpp (check_binary)", in_main("let a = 7.5; io::println(a % 2.0);"),
         (1, "", "$SRC:3:28: [E_TYPE] operator `%` needs two matching i8, i16, i32, i64, u32, u64, or usize operands, got f64 and f64; the remainder is defined only for i8, i16, i32, i64, u32, u64, and usize\n")),
    Case("E_TYPE-break-value-mixed", "한 `loop`의 break는 모두 값을 주거나 모두 주지 않는다",
         "compiler/prototype/engine.cpp (check_break)", in_main("loop { if true { break 1; } break; }"),
         (1, "", "$SRC:3:29: [E_TYPE] this `break` needs a value; the `break` at 3:18 gives this `loop` a value\n")),
    Case("E_TYPE-break-value-mixed-inside-value", "값 있는 break의 값 식 안에 있는 값 없는 break도 같은 `loop`의 break다",
         "compiler/prototype/engine.cpp (check_break)", in_main("loop { break break; }"),
         (1, "", "$SRC:3:14: [E_TYPE] this `break` needs a value; the `break` at 3:8 gives this `loop` a value\n")),
    Case("E_SYNTAX-string-range-pattern", "범위 패턴의 경계는 i32 리터럴이어야 한다",
         "compiler/prototype/parse.cpp:2055", in_main('match "a" { "a".."b" => {}, _ => {} }'),
         (1, "", "$SRC:3:16: [E_SYNTAX] range patterns require i32 literals\n")),
    Case("E_SYNTAX-bare-variant-pattern", "일반 페이로드 변형 패턴은 열거형 이름으로 한정해야 한다",
         "compiler/prototype/parse.cpp:2528",
         "module m;\nenum E { A(i32), B }\nfn main() { let e = E::A(1); match e { A(x) => {}, _ => {} } }\n",
         (1, "", "$SRC:3:40: [E_SYNTAX] a variant pattern must be qualified with its enum type, "
                 "as in Type::Variant; a bare name binds the whole value\n")),
    Case("E_SYNTAX-rest-not-last", "레코드 패턴의 '..'은 마지막에만 온다",
         "spec/grammar.ebnf (field_pats); compiler/prototype/parse.cpp:2163",
         "module m;\nenum E { A { x: i32, y: i32 } }\n"
         "fn main() { let e = E::A { x: 1, y: 2 }; match e { E::A { .., x } => {} } }\n",
         (1, "", "$SRC:3:63: [E_SYNTAX] expected '}' after '..' (the rest pattern must come last), "
                 "found identifier 'x'\n")),
    Case("E_TYPE-nested-variant-non-enum", "변형 패턴으로 정수 페이로드를 검사할 수 없다",
         "spec/diagnostics.md (중첩 변형 패턴의 페이로드 타입)",
         "module m;\nenum E { A(i32) }\nfn main() { let e = E::A(1); match e { E::A(E::A(x)) => {} } }\n",
         (1, "", "$SRC:3:45: [E_TYPE] a nested variant pattern needs an enum payload, got i32\n")),
    Case("E_SYNTAX-await-call", "'.await()'처럼 괄호를 붙이면 메서드가 아니라고 안내한다",
         "compiler/prototype/parse.cpp:2357", "module m;\nasync fn f() {}\nasync fn main() { f().await(); }\n",
         (1, "", "$SRC:3:28: [E_SYNTAX] '.await' is not a method; write 'expr.await' without parentheses\n")),
    Case("E_SYNTAX-range-lower-bound", "아래 경계를 생략한 범위는 거부한다",
         "compiler/prototype/parse.cpp:2453", in_main("for i in ..3 {}"),
         (1, "", "$SRC:3:10: [E_SYNTAX] a range needs a lower bound; ranges with an omitted bound are not "
                 "supported, write both, e.g. 0..n\n")),
    Case("E_SYNTAX-uncalled-qualified-path", "한정 경로 함수를 값으로 쓰면 검사기가 E_SYNTAX로 인자 목록을 요구한다",
         "compiler/prototype/engine.cpp:1744", in_main("let f = io::println;"),
         (1, "", "$SRC:3:9: [E_SYNTAX] qualified function path `io::println` requires an argument list\n")),
    Case("E_SYNTAX-struct-literal-in-if", "if 조건에 바로 쓴 구조체 리터럴은 괄호를 요구한다",
         "compiler/prototype/parse.cpp:2564", "module m;\nstruct S { x: i32; }\nfn main() { if S { x: 1 }.x == 1 {} }\n",
         (1, "", "$SRC:3:16: [E_SYNTAX] a struct literal cannot appear directly in an 'if' condition; wrap it in "
                 "parentheses, e.g. (S { ... })\n")),
    Case("E_SYNTAX-scope-body-result", "task::scope 본문은 결과 타입을 선언할 수 없다",
         "compiler/prototype/parse.cpp:2590",
         "module m;\nasync fn main() { task::scope(async |s| -> i32 { 1 }).await; }\n",
         (1, "", "$SRC:2:41: [E_SYNTAX] the task::scope body must return void\n")),
    Case("E_SYNTAX-generic-call", "제네릭 인자 경로는 호출이나 구조체 리터럴이 뒤따라야 한다",
         "compiler/prototype/parse.cpp:3327", in_main("let x = f::<i32>;"),
         (1, "", "$SRC:3:12: [E_SYNTAX] generic arguments are only supported as Vec::<T>, Arc::<T>, Point3::<Frame> and "
                 "Affine::<Ras,Lps>\n")),
    Case("E_SYNTAX-missing-semicolon", "let 뒤 ';' 누락은 다음 줄의 토큰을 가리킨다",
         "compiler/prototype/parse.cpp:1100 (unexpected)", in_main("let x = 1\nlet y = 2;"),
         (1, "", "$SRC:4:1: [E_SYNTAX] expected ';' after the let binding, found keyword 'let'\n")),
    Case("E_SYNTAX-unclosed-arguments", "닫히지 않은 인자 목록",
         "compiler/prototype/parse.cpp:2397", in_main("io::println(1;"),
         (1, "", "$SRC:3:14: [E_SYNTAX] expected ')' to close the argument list, found ';'\n")),
    Case("E_SYNTAX-unclosed-body", "닫히지 않은 함수 본문은 입력 끝을 가리킨다",
         "compiler/prototype/parse.cpp:1100", "module m;\nfn main() {\n",
         (1, "", "$SRC:3:1: [E_SYNTAX] expected '}' to close the function body, found end of input\n")),
    Case("E_SYNTAX-duplicate-test-attribute", "#[test]를 두 번 붙이면 두 번째 속성 이름을 가리킨다",
         "compiler/prototype/parse.cpp:741", "module m;\n#[test]\n#[test]\nfn t() {}\nfn main() {}\n",
         (1, "", "$SRC:3:3: [E_SYNTAX] duplicate #[test]\n")),
    Case("E_SYNTAX-test-id-empty", "#[test()]는 빈 괄호 대신 따옴표로 감싼 추적 ID를 요구한다",
         "compiler/prototype/frontend/parse.cpp:419", "module m;\n#[test()]\nfn t() {}\nfn main() {}\n",
         (1, "", "$SRC:2:8: [E_SYNTAX] expected a quoted trace ID, found ')'\n")),
    Case("E_SYNTAX-test-id-bad", "#[test(\"-bad\")]는 추적 ID 문법 검사로 거부한다",
         "compiler/prototype/frontend/parse.cpp:419", "module m;\n#[test(\"-bad\")]\nfn t() {}\nfn main() {}\n",
         (1, "", "$SRC:2:8: [E_SYNTAX] trace IDs must start with an ASCII letter or digit and contain only letters, "
                 "digits, '-', '_' or '.'\n")),
    Case("E_SYNTAX-test-id-two-args", "#[test(\"A\", \"B\")]는 단일 테스트 ID만 허용한다",
         "compiler/prototype/frontend/parse.cpp:420", "module m;\n#[test(\"A\", \"B\")]\nfn t() {}\nfn main() {}\n",
         (1, "", "$SRC:2:11: [E_SYNTAX] expected ')' after test ID, found ','\n")),
    Case("E_SYNTAX-verifies-without-test", "#[verifies]는 #[test] 함수에만 붙는다",
         "docs/usage.md#요구사항과-테스트-연결-검사하기; compiler/prototype/parse.cpp:785",
         "module m;\n#[verifies(\"REQ-1\")]\nfn t() {}\nfn main() {}\n",
         (1, "", "$SRC:2:1: [E_SYNTAX] #[verifies] requires #[test] on the same function\n")),
    Case("E_SYNTAX-req-on-test", "#[req]는 구현 함수에 붙인다",
         "compiler/prototype/parse.cpp:787", "module m;\n#[test]\n#[req(\"REQ-1\")]\nfn t() {}\nfn main() {}\n",
         (1, "", "$SRC:2:1: [E_SYNTAX] put #[req] and #[risk_control] on an implementation function\n")),
    Case("E_SYNTAX-trace-id", "추적 ID는 ASCII 글자·숫자로 시작한다",
         "compiler/prototype/parse.cpp:731", "module m;\n#[req(\"-bad\")]\nfn f() {}\nfn main() {}\n",
         (1, "", "$SRC:2:7: [E_SYNTAX] trace IDs must start with an ASCII letter or digit and contain only letters, "
                 "digits, '-', '_' or '.'\n")),
)

# ----- E_TYPE ---------------------------------------------------------------------------------------

TYPE_CASES = (
    Case("E_PROFILE-dev-in-product", "제품 모듈에서 dev:: 호출은 E_PROFILE로 거부된다",
         "docs/02-syntax.md §2.14 (#103)",
         "module pump.control;\nfn main() {\n    dev::trace(\"leak\");\n}\n",
         (1, "", "$SRC:3:5: [E_PROFILE] `dev::trace` is only allowed in `#[test]` functions or dev/test modules; remove development hooks from product modules\n"),
         ("check",)),
    Case("E_TYPE-small-unsigned-from-float", "f64의 정수 값도 u8로 좁힐 수 없다",
         "docs/02-syntax.md#23-바인딩과-기본-타입",
         "module widths;\nfn main() { let value: f64 = 19.0; let narrow: u8 = value as u8; }\n",
         (1, "", "$SRC:2:59: [E_TYPE] cannot cast f64 to u8 without losing values\n")),
    Case("E_TYPE-main-params", "main은 매개변수를 받지 않으며 선언 위치와 고칠 형태를 안내한다",
         "spec/diagnostics.md (E_TYPE); compiler/prototype/engine.cpp:862", "module m;\nfn main(x: i32) {}\n",
         (1, "", "$SRC:2:4: [E_TYPE] `main` must take no parameters but declares 1 argument; declare it as `fn main()`\n")),
    Case("E_TYPE-main-result", "main의 결과는 void, i32 또는 내장 Error를 사용하는 Result<void>다",
         "compiler/prototype/engine.cpp:867", "module m;\nfn main() -> f64 { 1.0 }\n",
         (1, "", "$SRC:2:14: [E_TYPE] `main` must return void, i32 or Result<void> with the built-in Error type, got f64\n")),
    Case("E_TYPE-test-signature", "#[test] 함수는 매개변수가 없다",
         "compiler/prototype/engine.cpp:846", "module m;\n#[test]\nfn t(x: i32) {}\nfn main() {}\n",
         (1, "", "$SRC:3:4: [E_TYPE] #[test] functions must take no parameters and return void or i32\n")),
    Case("E_TYPE-unknown-type", "선언하지 않은 타입 이름은 지원 타입 목록과 함께 거부한다",
         "compiler/prototype/engine.cpp:423", "module m;\nfn f(x: Foo) {}\nfn main() {}\n",
         (1, "", "$SRC:2:9: [E_TYPE] unsupported type `Foo`; supported types are f64, f64[unit], i8, i16, i32, i32[unit], "
                 "i64, u8, u16, u32, u64, usize, bool, char, str, &str, String, void, Point3<Frame>, Affine<From,To>, Phi<str>, "
                 "PatientId, Channel<i32>, AtomicI32, arrays [T;N] and declared structs or enums\n")),
    Case("E_TYPE-void-array-element", "배열 원소는 void일 수 없다",
         "compiler/prototype/engine.cpp:342", "module m;\nfn f(x: [void; 2]) {}\nfn main() {}\n",
         (1, "", "$SRC:2:9: [E_TYPE] array elements cannot have type void; use a value type such as f64\n")),
    Case("E_TYPE-range-element", "범위 타입은 Range<i32>뿐이다",
         "compiler/prototype/engine.cpp:375", "module m;\nfn f(r: Range<f64>) {}\nfn main() {}\n",
         (1, "", "$SRC:2:9: [E_TYPE] unsupported range type `Range<f64>`; write Range<i32>\n")),
    Case("E_TYPE-channel-element", "Channel requires a storable value type",
         "compiler/prototype/engine_types.cpp",
         "module m;\nfn f(c: Channel<void>) {}\nfn main() {}\n",
         (1, "", "$SRC:2:9: [E_TYPE] unsupported channel type `Channel<void>`; Channel requires a storable value type\n")),
    Case("E_TYPE-channel-bare", "원소 타입 없는 Channel",
         "compiler/prototype/engine.cpp:392", "module m;\nfn f(c: Channel) {}\nfn main() {}\n",
         (1, "", "$SRC:2:9: [E_TYPE] `Channel` needs its element type; write Channel<i32>\n")),
    Case("E_TYPE-recursive-field", "값으로 자기 자신을 담는 구조체",
         "compiler/prototype/engine.cpp:727", "module m;\nstruct S { next: S; }\nfn main() {}\n",
         (1, "", "$SRC:2:8: [E_TYPE] recursive by-value field in struct `S`\n")),
    Case("E_TYPE-void-field", "필드는 void일 수 없다",
         "compiler/prototype/engine.cpp:763", "module m;\nstruct S { x: void; }\nfn main() {}\n",
         (1, "", "$SRC:2:12: [E_TYPE] a field cannot have type void\n")),
    Case("E_TYPE-void-parameter", "매개변수는 void일 수 없다",
         "compiler/prototype/engine.cpp:838", "module m;\nfn f(x: void) {}\nfn main() {}\n",
         (1, "", "$SRC:2:9: [E_TYPE] parameter `x` of `f` cannot have type void; use a value type such as f64 or str\n")),
    Case("E_TYPE-missing-result", "값을 반환해야 하는 함수가 값 없이 끝날 수 있다",
         "compiler/prototype/engine.cpp:1085", "module m;\nfn f(b: bool) -> i32 { if b { return 1; } }\nfn main() {}\n",
         (1, "", "$SRC:2:24: [E_TYPE] return value of `f` expects i32, but the expression produces no value (void)\n")),
    Case("E_TYPE-bare-return", "값을 반환해야 하는 함수의 맨 return;",
         "compiler/prototype/engine.cpp:985", "module m;\nfn f() -> i32 { return; }\nfn main() {}\n",
         (1, "", "$SRC:2:17: [E_TYPE] bare `return;` in `f`, which must return i32; return a value of that type\n")),
    Case("E_TYPE-void-function-value", "void 함수 본문이 값을 낸다",
         "compiler/prototype/engine.cpp:1044", "module m;\nfn f() { 1 }\nfn main() {}\n",
         (1, "", "$SRC:2:10: [E_TYPE] `f` returns void but this produces i32; remove the value or declare `-> i32`\n")),
    Case("E_TYPE-contract-output", "계약 조건식에서 출력하면 정적 오류다",
         "spec/diagnostics.md:24 (조건식에서 출력하면 E_TYPE); compiler/prototype/engine.cpp:1927",
         "module m;\nfn f(n: i32) -> i32 pre(io::println(n) == 1) { n }\nfn main() {}\n",
         (1, "", "$SRC:2:25: [E_TYPE] a contract predicate cannot write output\n")),
    Case("E_TYPE-assert-read-input", "assert 조건식에서 입력을 읽으면 정적 오류다",
         "spec/diagnostics.md:34 (계약이나 assert 조건식에서 읽으면 E_TYPE); compiler/prototype/engine.cpp:1981",
         in_main('assert(io::read_line() == "x");'),
         (1, "", "$SRC:3:8: [E_TYPE] a contract or assert predicate cannot read input with `io::read_line()`\n")),
    Case("E_TYPE-let-void", "void 결과를 바인딩한다",
         "compiler/prototype/engine.cpp:1020", in_main("let x = io::println(1);"),
         (1, "", "$SRC:3:9: [E_TYPE] `let x` cannot bind a void value; the expression produces no result\n")),
    Case("E_TYPE-argument-type", "인자 타입 불일치는 몇 번째 인자인지와 매개변수 이름을 밝힌다",
         "compiler/prototype/engine.cpp:1123", "module m;\nfn f(x: i32) {}\nfn main() { f(true); }\n",
         (1, "", "$SRC:3:15: [E_TYPE] argument 1 (`x`) of `f` expects i32 but receives bool\n")),
    Case("E_TYPE-argument-count", "인자 개수 불일치",
         "compiler/prototype/engine.cpp:1178", "module m;\nfn f(x: i32) {}\nfn main() { f(1, 2); }\n",
         (1, "", "$SRC:3:13: [E_TYPE] `f` expects 1 argument but 2 were given\n")),
    Case("E_TYPE-builtin-argument-count", "내장 함수 text::field의 인자 개수",
         "docs/usage.md:494 (text::field(value, separator, index)); compiler/prototype/engine.cpp:1178", in_main('let x = text::field("a", "|");'),
         (1, "", "$SRC:3:9: [E_TYPE] `text::field` expects 3 arguments but 2 were given\n")),
    Case("E_TYPE-display-array", "배열은 직접 출력하지 않고 원소나 길이를 안내한다(기본 정수 리터럴은 i32다)",
         "compiler/prototype/engine.cpp:1169", in_main("let xs = [1, 2]; io::println(xs);"),
         (1, "", "$SRC:3:30: [E_TYPE] `io::println` cannot display [i32; 2] directly; display an element such as "
                 "`values[0]` or the length `values.len()`\n")),
    Case("E_TYPE-display-atomic", "AtomicI32는 불투명하며 .load()를 안내한다",
         "compiler/prototype/engine.cpp:1162", in_main("let a = AtomicI32::new(1); io::println(a);"),
         (1, "", "$SRC:3:40: [E_TYPE] `io::println` cannot display opaque AtomicI32; display its value with `.load()`\n")),
    Case("E_TYPE-break-outside-loop", "루프 밖 break",
         "compiler/prototype/engine.cpp:1260", in_main("break;"),
         (1, "", "$SRC:3:1: [E_TYPE] `break` requires an enclosing loop in the same function, task body or predicate\n")),
    Case("E_TYPE-pattern-other-enum", "다른 열거형의 변형 패턴",
         "compiler/prototype/engine.cpp:1355",
         "module m;\nenum E { A, B }\nenum F { C }\nfn main() { let e = E::A; match e { F::C => {}, _ => {} } }\n",
         (1, "", "$SRC:4:37: [E_TYPE] expected a variant of `E`, got `F::C`\n")),
    Case("E_TYPE-pattern-form", "튜플 변형을 레코드 패턴으로 쓴다",
         "compiler/prototype/engine.cpp:1360",
         "module m;\nenum E { A(i32), B }\nfn main() { let e = E::A(1); match e { E::A { x } => {}, _ => {} } }\n",
         (1, "", "$SRC:3:40: [E_TYPE] pattern form does not match variant `E::A`\n")),
    Case("E_TYPE-pattern-slots", "튜플 패턴의 칸이 너무 많다",
         "compiler/prototype/engine.cpp:1363",
         "module m;\nenum E { A(i32), B }\nfn main() { let e = E::A(1); match e { E::A(x, y) => {}, _ => {} } }\n",
         (1, "", "$SRC:3:40: [E_TYPE] too many slots in tuple pattern `E::A`\n")),
    Case("E_TYPE-pattern-literal-kind", "bool 대상에 정수 패턴",
         "compiler/prototype/engine.cpp:1489", in_main("let b = true; match b { 1 => {}, _ => {} }"),
         (1, "", "$SRC:3:25: [E_TYPE] expected a bool pattern\n")),
    Case("E_TYPE-for-sequence", "for는 고정 배열, Range<i32>, 슬라이스 또는 공유 대여한 Vec를 순회한다",
         "examples/cpu_jobs.sal (5:18 주석); compiler/prototype/engine.cpp:1544", in_main("for x in 5 {}"),
         (1, "", "$SRC:3:10: [E_TYPE] `for` expects a fixed array [T; N], Range<i32>, slice (&[T]/&mut [T]), or shared Vec (`&values`), found i32\n")),
    Case("E_TYPE-match-subject", "match 대상 타입은 bool, i8, i16, i32, char, str, 열거형이다",
         "compiler/prototype/engine.cpp:1597", in_main("let x = 1.5; match x { _ => {} }"),
         (1, "", "$SRC:3:20: [E_TYPE] match subject must be bool, i8, i16, i32, char, str or an enum, got f64\n")),
    Case("E_TYPE-scope-as-value", "태스크 스코프 이름은 값으로 쓸 수 없다",
         "compiler/prototype/engine.cpp:1747",
         "module m;\nasync fn main() { task::scope(async |s| { let t = s; }).await; }\n",
         (1, "", "$SRC:2:51: [E_TYPE] task scope `s` can only be used as the receiver of a scope method; it cannot "
                 "be copied, stored, passed, returned or used as a value\n")),
    Case("E_TYPE-scope-method", "스코프에 없는 메서드는 쓸 수 있는 메서드를 나열한다",
         "compiler/prototype/engine.cpp:2491", "module m;\nasync fn main() { task::scope(async |s| { s.wait(); }).await; }\n",
         (1, "", "$SRC:2:45: [E_TYPE] task scope `s` has no method `.wait()`; use `.spawn(...)`, `.spawn_parallel(...)` "
                 "or `.join_next().await`\n")),
    Case("E_TYPE-enum-literal", "열거형은 변형으로만 만든다",
         "compiler/prototype/engine.cpp:1771", "module m;\nenum E { A, B }\nfn main() { let e = E {}; }\n",
         (1, "", "$SRC:3:21: [E_TYPE] construct an enum through one of its named variants\n")),
    Case("E_TYPE-missing-field", "구조체 리터럴의 빠진 필드",
         "compiler/prototype/engine.cpp:1837", "module m;\nstruct S { x: i32; y: i32; }\nfn main() { let s = S { x: 1 }; }\n",
         (1, "", "$SRC:3:21: [E_TYPE] missing field `y` in `S`\n")),
    Case("E_TYPE-field-on-scalar", "스칼라에는 필드가 없다",
         "compiler/prototype/engine.cpp:1846", in_main("let x: i32 = 1; io::println(x.y);"),
         (1, "", "$SRC:3:31: [E_TYPE] field `y` is not available on i32\n")),
    Case("E_TYPE-sleep-as-value", "time::sleep_until은 바로 await해야 한다",
         "docs/usage.md#가상-시계로-타임아웃-재현하기; compiler/prototype/engine.cpp:1949",
         "module m;\nasync fn main() { let t = time::sleep_until(1); }\n",
         (1, "", "$SRC:2:27: [E_TYPE] `time::sleep_until(...)` must be awaited directly in an async function: write "
                 "`time::sleep_until(deadline).await`; a sleep is not a value and cannot be stored, passed or spawned\n")),
    Case("E_TYPE-sleep-tick-type", "sleep_until의 절대 틱은 i32다",
         "spec/diagnostics.md:30 (타입이 다르면 check에서 E_TYPE); compiler/prototype/engine.cpp:1123",
         "module m;\nasync fn main() { time::sleep_until(1.5).await; }\n",
         (1, "", "$SRC:2:37: [E_TYPE] deadline of `time::sleep_until` expects i32 but receives f64\n")),
    Case("E_TYPE-point-frame", "Point3::new는 좌표계를 명시한다",
         "compiler/prototype/engine.cpp:2061", in_main("let p = Point3::new(1.0[mm], 2.0[mm], 3.0[mm]);"),
         (1, "", "$SRC:3:9: [E_TYPE] `Point3::new` needs an explicit frame; write `Point3::<Lps>::new(...)` or "
                 "`Point3::<Ras>::new(...)`\n")),
    Case("E_TYPE-async-call-value", "async 함수 호출은 await하거나 spawn한다",
         "compiler/prototype/engine.cpp:2102", "module m;\nasync fn f() {}\nasync fn main() { f(); }\n",
         (1, "", "$SRC:3:19: [E_TYPE] `f` is an async function; await the call directly (`f(...).await`) or spawn it "
                 "in a task scope, this call does not produce a storable future\n")),
    Case("E_TYPE-await-sync-call", "동기 함수 호출에는 .await를 쓸 수 없다",
         "compiler/prototype/engine.cpp:2387", "module m;\nfn f() {}\nasync fn main() { f().await; }\n",
         (1, "", "$SRC:3:23: [E_TYPE] `.await` applies only to an owned future, a call of an async function or method, "
                 "a channel `.send(value)` "
                 "or `.recv()`, a scope's `.join_next()`, `time::sleep_until(deadline)`, `task::scope(...)` or "
                 "`task::timeout_at(...)`\n")),
    Case("E_TYPE-await-outside-async", ".await는 async 함수 안에서만 쓴다",
         "compiler/prototype/engine.cpp:2354", "module m;\nasync fn f() {}\nfn main() { f().await; }\n",
         (1, "", "$SRC:3:17: [E_TYPE] `.await` is only available in an async function; declare `async fn main`\n")),
    Case("E_TYPE-await-clock", "time::now()는 기다리지 않는다",
         "compiler/prototype/engine.cpp:2383", "module m;\nasync fn main() { let t = time::now().await; }\n",
         (1, "", "$SRC:2:39: [E_TYPE] `time::now()` reads the clock immediately and returns i32; remove the `.await`\n")),
    Case("E_TYPE-send-not-awaited", "채널 send는 바로 await한다",
         "compiler/prototype/engine.cpp:2455", "module m;\nasync fn main() { let c = channel::bounded(1); c.send(1); }\n",
         (1, "", "$SRC:2:50: [E_TYPE] channel `.send(...)` must be awaited directly, e.g. `channel.send(value).await`\n")),
    Case("E_TYPE-send-value-type", "Channel<i32>에 다른 타입의 값을 보낸다",
         "spec/diagnostics.md:28; compiler/prototype/engine.cpp:1123",
         "module m;\nasync fn main() { let c = channel::bounded(1); c.send(true).await; }\n",
         (1, "", "$SRC:2:55: [E_TYPE] value sent on Channel<i32> expects i32 but receives bool\n")),
    Case("E_TYPE-spawn-sync", ".spawn에는 async 함수 호출을 넘긴다",
         "compiler/prototype/engine.cpp:2513",
         "module m;\nfn w() {}\nasync fn main() { task::scope(async |s| { s.spawn(w()); }).await; }\n",
         (1, "", "$SRC:3:51: [E_TYPE] `.spawn` needs a call of an async function; `w` is not async\n")),
    Case("E_TYPE-cpu-job-result", "CPU 잡은 i32를 반환하는 동기 함수다",
         "docs/usage.md#cpu-잡의-우선순위와-결과-확인하기; compiler/prototype/engine.cpp:2510",
         "module m;\nfn k() -> f64 { 1.0 }\nasync fn main() { task::scope(async |s| { s.spawn_parallel(k()); }).await; }\n",
         (1, "", "$SRC:3:60: [E_TYPE] a CPU job needs a synchronous Salus function returning i32\n")),
    Case("E_TYPE-atomic-bool", "AtomicI32에 bool을 넣는다",
         "spec/diagnostics.md:32; compiler/prototype/engine.cpp:1123", in_main("let a = AtomicI32::new(true);"),
         (1, "", "$SRC:3:24: [E_TYPE] initial value of `AtomicI32::new` expects i32 but receives bool\n")),
    Case("E_TYPE-unary-operand", "단항 '-'의 피연산자는 부호 있는 숫자 타입이다",
         "compiler/prototype/engine.cpp:2574", in_main("let b = -true;"),
         (1, "", "$SRC:3:9: [E_TYPE] unary `-` requires a signed numeric operand (f32, f64, i8, i16, i32, or i64) but got bool\n")),
    Case("E_TYPE-immutable-assignment", "let 바인딩에 대입한다",
         "compiler/prototype/engine.cpp:2597", in_main("let x: i32 = 1; x = 2;"),
         (1, "", "$SRC:3:17: [E_TYPE] cannot assign to immutable binding `x`; declare it with `var`\n")),
    Case("E_TYPE-mixed-integer-arithmetic", "i32 문맥에서 f64를 섞는다",
         "compiler/prototype/engine.cpp:2660", in_main("let a: i32 = 1; let b = 2.0; let c: i32 = a + b;"),
         (1, "", "$SRC:3:45: [E_TYPE] operator `+` needs two i32 operands for integer arithmetic, got i32 and f64\n")),
    Case("E_TYPE-text-comparison", "문자열에는 순서 비교가 없다",
         "compiler/prototype/engine.cpp:2653", in_main('let b = "a" < "b";'),
         (1, "", "$SRC:3:13: [E_TYPE] comparison `<` is not defined for str\n")),
    Case("E_TYPE-block-const", "함수 안 지역 const는 허용된 스칼라·범위 타입만 받는다",
         "compiler/prototype/typeck/engine_checker_decls.cpp (check_let)",
         in_main("const BAD: f64 = 1.0;"),
         (1, "", "$SRC:3:12: [E_TYPE] a block const requires i8, i16, u8, u16, u32, u64, usize, char, i32[unit] or a range type\n")),
    Case("E_TYPE-text-plus", "문자열 덧셈 대신 f-문자열을 안내한다",
         "compiler/prototype/engine.cpp:2697", in_main('let s = "a" + "b";'),
         (1, "", "$SRC:3:13: [E_TYPE] operator `+` requires f64 operands but got str and str; build text with an "
                 "f-string instead\n")),
    Case("E_TYPE-empty-array", "빈 배열은 원소 타입을 추론할 수 없다",
         "compiler/prototype/engine.cpp:2802", in_main("let xs = [];"),
         (1, "", "$SRC:3:10: [E_TYPE] cannot infer the element type of the empty array `[]`; give it a type, e.g. "
                 "`let values: [f64;0] = [];`\n")),
    Case("E_TYPE-index-scalar", "배열이 아닌 값에 첨자를 쓴다",
         "compiler/prototype/engine.cpp:2861", in_main("let x: i32 = 1; let y = x[0];"),
         (1, "", "$SRC:3:26: [E_TYPE] cannot index i32; only arrays `[T;N]`, `Vec<T>`, and slices can be indexed\n")),
    Case("E_TYPE-index-type", "배열 첨자의 타입은 i32다",
         "spec/diagnostics.md:26; compiler/prototype/engine.cpp:1123", in_main("let xs = [1, 2]; let y = xs[1.5];"),
         (1, "", "$SRC:3:29: [E_TYPE] array index expects i32 but receives f64\n")),
    Case("E_TYPE-cast-void", "void로 변환할 수 없다",
         "compiler/prototype/engine.cpp:2880", in_main("let x = 1 as void;"),
         (1, "", "$SRC:3:11: [E_TYPE] cannot cast to void\n")),
    Case("E_TYPE-cast-f64-to-i32", "f64에서 i32로 좁히는 변환은 거부한다",
         "spec/diagnostics.md (E_TYPE: f64에서 i32로의 변환); compiler/prototype/engine.cpp:2928",
         in_main("let x = 1.5; let y = x as i32;"),
         (1, "", "$SRC:3:24: [E_TYPE] cannot cast f64 to i32; only integer literals and i32 values can be used as i32, "
                 "f64 values and quantities are never narrowed\n")),
    Case("E_TYPE-cast-bool", "bool은 f64로 변환하지 않는다",
         "compiler/prototype/engine.cpp:2898", in_main("let x = true as f64;"),
         (1, "", "$SRC:3:14: [E_TYPE] cannot cast bool to f64\n")),
    Case("E_TYPE-i32-literal-range", "i32 문맥(i32로 선언한 let)의 정수 리터럴이 i32 범위를 넘으면 정적 오류다",
         "spec/diagnostics.md:20; compiler/prototype/i32.cpp:33", in_main("let x: i32 = 2147483648;"),
         (1, "", "$SRC:3:14: [E_TYPE] i32 literal is out of range [-2147483648, 2147483647]\n")),
    Case("E_TYPE-if-condition", "if 조건은 bool이다",
         "spec/diagnostics.md (E_TYPE: if의 bool 조건); compiler/prototype/engine.cpp:1123", in_main("if 1 { }"),
         (1, "", "$SRC:3:4: [E_TYPE] `if` condition expects bool but receives i32\n")),
    Case("E_TYPE-if-branches", "if 두 분기의 결과 타입이 다르면 else 분기를 가리킨다",
         "spec/diagnostics.md (E_TYPE: 분기 결과 타입); compiler/prototype/engine.cpp:1123",
         in_main('let x = if true { 1 } else { "a" };'),
         (1, "", "$SRC:3:28: [E_TYPE] `else` branch expects i32 but receives str\n")),
    Case("E_TYPE-generic-method-unused-body", "한 번도 부르지 않은 제네릭 메서드 본문의 `T`와 무관한 타입 오류를 정의 지점에서 "
         "거부한다(docs/anomalies.md ANO-008)",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (check_generic_definition)",
         "module m;\nstruct Probe { fn echo<T>(&self, v: T) -> T { let x: i32 = true; v } }\n"
         "fn main() { let probe = Probe {}; }\n",
         (1, "", "$SRC:2:60: [E_TYPE] let x expects i32 but receives bool\n")),
    Case("OK-generic-method-definition-valid", "올바른 제네릭 메서드는 부르든(echo) 부르지 않든(keep·count, 구체화하지 않은 "
         "Box<T>의 get) 정의 지점 검사를 통과한다",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (check_generic_definition)",
         "module m;\nstruct Probe {\n    fn echo<T>(&self, v: T) -> T { v }\n    fn keep<T>(&self, v: T) -> T { let w = v; w }\n"
         "    fn count<T>(&self, v: T) -> i32 { let n: i32 = 1; n }\n}\n"
         "struct Box<T> { value: T; fn get(self) -> T { self.value } }\n"
         "fn main() { let probe = Probe {}; let x = probe.echo::<i32>(7); }\n",
         (0, "", "")),
    Case("OK-generic-method-T-dependent-unused", "한계: 부르지 않은 제네릭 메서드에서 `T`에 따라 성립 여부가 갈리는 본문"
         "(`v + 1`, `let n: i32 = v;`, `v`를 두 번 이동)은 정의 지점에서 거부하지 않는다. 시제품의 메서드 타입 매개변수에는 "
         "컨셉 제약이 없어 `T`가 지원하는 연산을 정할 수 없다. 세 본문은 `T` 타입의 `v`를 적은 문장에서만 실패할 수 있어 "
         "보고하지 않으며, 이런 연산은 특수화 시점에만 검사된다",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (definition_taint)",
         "module m;\nstruct Probe {\n    fn add_one<T>(&self, v: T) -> T { v + 1 }\n"
         "    fn only_i32<T>(&self, v: T) -> i32 { let n: i32 = v; n }\n"
         "    fn copy_twice<T>(&self, v: T) -> T { let a = v; let b = v; b }\n}\n"
         "fn main() { let probe = Probe {}; }\n",
         (0, "", "")),
    Case("OK-generic-method-T-touching-signature", "어떤 `T`로는 성립하는 본문은 부르지 않아도 거부하지 않는다. 서명이나 "
         "문장이 타입 매개변수에 닿는 곳의 진단은 문구에 구체 타입이 없어도(`Result` 오류 타입, `&T`, `?`, `.into()`, "
         "`Ok(())` 패턴, 다른 타입 인자로의 재특수화) 버린다. 필드가 `Point3<F>`인 `Cursor<F>`도 구체화하지 않으면 통과한다"
         "(교차검증 B1·F1(b))",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (definition_taint)",
         "module m;\nenum Bad { A, B }\n"
         "struct Maker<E> { e: E; fn fail(self) -> Result<i32, E> { Err(self.e) } fn code(&self) -> i32 { 7 } }\n"
         "struct Scanner;\nstruct Cursor<F> { pos: Point3<F>; fn a(&self) -> i32 { 1 } fn b(&self) -> i32 { 2 } }\n"
         "struct Probe {\n"
         "    fn failing<E>(&self, e: E) -> Result<i32, E> { Err(e) }\n"
         "    fn show<T>(&self, item: &T) -> i32 { 1 }\n"
         "    fn try_it<T>(&self, v: T) -> Result<i32> { let x = v?; Ok(x) }\n"
         "    fn wrap<T>(&self, v: T) -> Result<T> { Ok(v) }\n"
         "    fn into_string<T>(&self, v: T) -> String { v.into() }\n"
         "    fn done<T>(&self, r: Result<T>) -> i32 { match r { Ok(()) => 1, Err(_) => 0 } }\n"
         "    fn fixed<T>(&self, n: i32) -> i32 { if n == 0 { 3 } else { self.fixed::<f64>(n - 1) } }\n"
         "    fn fixed_i32<T>(&self, n: i32) -> i32 { if n == 0 { 3 } else { self.fixed_i32::<i32>(n - 1) } }\n"
         "    fn fixed_bool<T>(&self, n: i32) -> i32 { if n == 0 { 3 } else { self.fixed_bool::<bool>(n - 1) } }\n"
         "    fn fixed_string<T>(&self, n: i32) -> i32 { if n == 0 { 3 } else { self.fixed_string::<String>(n - 1) } }\n"
         "}\n"
         "fn main() { let m = Maker::<Bad> { e: Bad::A }; let n = m.code(); let p = Probe {}; }\n",
         (0, "", "")),
    Case("OK-generic-method-taint-rules", "닿는 문장을 정하는 규칙마다 하나씩 둔다. 결과 타입이 `T`면 `return`도 닿고(z), "
         "닿는 문장이 묶은 이름을 읽는 문장도 닿고(w), 제네릭 구조체 메서드의 `self`도 닿고(Box의 get), 필드 접근(fx)과 "
         "`T` 매개변수를 쓰는 사후 조건(post)도 닿는다. 규칙 하나를 빼면 i32에서 성립하는 본문이 다른 시험 타입에서 "
         "거부된다",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (definition_taint)",
         "module m;\nstruct P { x: i32; }\n"
         "struct Box<T> { value: T; fn get(&self) -> i32 { let n: i32 = self.value; n } }\n"
         "struct Probe {\n"
         "    fn z<T>(&self, v: T) -> T { let q: i32 = 1; return q; }\n"
         "    fn w<T>(&self, v: T) -> i32 { let a = v; let b: i32 = a; b }\n"
         "    fn fx<T>(&self, v: T) -> i32 { v.x }\n"
         "    fn post<T>(&self, v: T) -> Result<_> post(r: v == 1) { Ok(1) }\n"
         "}\n"
         "fn main() { let p = Probe {}; }\n",
         (0, "", "")),
    Case("OK-generic-method-inferred-or-self-respecialized", "추론하는 결과 타입(`Result<_>`)은 표기에 `T`가 없어도 닿는 것으로 "
         "보고(pick·pick_unit·pick_return), 제네릭 구조체 메서드가 수신자의 구체 타입으로 자기 자신을 다시 특수화하다 난 "
         "실패는 직접(Node의 count)이든 다른 메서드를 거치든(Chain의 count→step) 판정하지 않는다. 모두 부르면 통과하는 "
         "본문이다(교차검증 B2)",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (definition_taint, specialize_method)",
         "module m;\nstruct Probe {\n"
         "    fn pick<T>(&self, r: Result<T>, n: i32) -> Result<_> { if n > 0 { return r; } Ok(1) }\n"
         "    fn pick_unit<T>(&self, r: Result<T>, n: i32) -> Result<_> { if n > 0 { return r; } Ok(()) }\n"
         "    fn pick_return<T>(&self, r: Result<T>, n: i32) -> Result<_> { if n > 0 { return r; } return Ok(1); }\n"
         "}\n"
         "struct Node<T> { value: T; fn count(&self, d: i32) -> i32 { if d == 0 { return 0; } "
         "let inner = Node::<i32> { value: 1 }; inner.count(d - 1) + 1 } }\n"
         "struct Chain<T> { value: T; fn count(&self, d: i32) -> i32 { if d == 0 { return 0; } "
         "let inner = Chain::<i32> { value: 1 }; inner.step(d) } fn step(&self, d: i32) -> i32 { self.count(d - 1) + 1 } }\n"
         "fn main() { let p = Probe {}; }\n",
         (0, "", "")),
    Case("OK-generic-method-shared-word-unused", "한계: 닿는 문장과 낱말을 하나라도 공유하는 문장은 닿는 문장이다. "
         "`Option`·`Some`을 함께 적은 둘째 문장의 미선언 이름(share), 결과 타입이 `T`인 메서드 안의 지역 함수 꼬리 식"
         "(local)은 부르지 않으면 보고하지 않는다. 앞의 닿는 문장에서 시험 특수화가 멈추면 뒤의 오류도 보지 못한다(after)",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (definition_taint)",
         "module m;\nstruct Probe {\n"
         "    fn share<T>(&self, v: T) -> i32 { let w: Option<T> = Some(v); let m: Option<i32> = Some(missing); 1 }\n"
         "    fn local<T>(&self, v: T) -> T { fn inner(n: i32) -> i32 { n + nope } v }\n"
         "    fn after<T>(&self, v: T) -> T { fn inner() -> i32 { missing_a } let b = missing_b; v }\n"
         "}\n"
         "fn main() { let p = Probe {}; }\n",
         (0, "", "")),
    Case("E_TYPE-generic-method-unused-missing-return", "닿는 문장이 없고 결과 타입도 `T`가 아니면 본문 끝의 결과 누락도 "
         "정의 지점에서 보고한다. 진단의 함수 이름은 시험 타입이 아니라 선언의 `::<T>`다",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (check_generic_definition)",
         "module m;\nstruct Probe { fn a<T>(&self, v: T) -> i32 { } }\nfn main() { let p = Probe {}; }\n",
         (1, "", "$SRC:2:19: [E_TYPE] `Probe::a::<T>` must return i32 but can reach the end without a value; add "
                 "`return value;` or a final expression\n")),
    Case("E_TYPE-generic-method-unused-result", "부르지 않은 제네릭 메서드에서 `T`와 무관하게 묶고 읽지 않은 `Result`를 "
         "정의 지점에서 거부한다(CL-08)",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (check_generic_definition)",
         "module m;\nfn store() -> Result<void> { Ok(()) }\n"
         "struct Probe { fn echo<T>(&self, v: T) -> T { let pending = store(); v } }\nfn main() { let probe = Probe {}; }\n",
         (1, "", "$SRC:3:51: [E_TYPE] unused Result bound to `pending`; handle it or bind it with `let _ =`\n")),
    Case("E_TYPE-reassigned-unread-result", "읽지 않은 `Result`를 담은 `var`에 다시 대입하면 대입 위치에서 거부한다. 뒤에서 그 "
         "이름을 읽어도 첫 값은 버려진다(CL-08, ANO-010)",
         "docs/02-syntax.md#28-오류와-옵셔널; compiler/prototype/ownership.cpp (overwrite)",
         "module m;\nfn store() -> Result<void> { Ok(()) }\n"
         "fn main() -> Result<void> {\n    var pending = store();\n    pending = store();\n    pending?;\n}\n",
         (1, "", "$SRC:5:5: [E_TYPE] unused Result in `pending` is overwritten; handle it or discard it with "
                 "`let _ = pending;` on every path before assigning\n")),
    Case("E_TYPE-reassigned-unread-owned-future", "소유 퓨처는 `Result`와 다른 고칠 방법(`.await`)을 안내한다(CL-08, ANO-010)",
         "docs/02-syntax.md#28-오류와-옵셔널; compiler/prototype/ownership.cpp (overwrite)",
         "module m;\nasync fn main() {\n    let make = || async move { 1 };\n    var job = make();\n    job = make();\n"
         "    io::println(job.await);\n}\n",
         (1, "", "$SRC:5:5: [E_TYPE] unused owned future in `job` is overwritten; await it or discard it with "
                 "`let _ = job;` on every path before assigning\n")),
    Case("E_TYPE-reassigned-result-never-read", "마지막으로 대입한 `Result`를 스코프 끝까지 읽지 않으면 그 대입 위치에서 "
         "거부한다(CL-08, ANO-010)",
         "docs/02-syntax.md#28-오류와-옵셔널; compiler/prototype/ownership.cpp (require_last_read)",
         "module m;\nfn store() -> Result<void> { Ok(()) }\n"
         "fn main() -> Result<void> {\n    var pending = store();\n    pending?;\n    pending = store();\n}\n",
         (1, "", "$SRC:6:5: [E_TYPE] unused Result assigned to `pending`; handle it or discard it with "
                 "`let _ = pending;`\n")),
    Case("E_TYPE-deref-non-reference", "참조가 아닌 값의 역참조는 `*` 위치에서 거부한다. 지역 수량은 소유한 값이다(#92)",
         "docs/02-syntax.md#26-열거형과-패턴-매칭; compiler/prototype/engine.cpp (check_dereference)",
         in_main("    let dose = 2.5[mg];\n    io::println(*dose);"),
         (1, "", "$SRC:4:17: [E_TYPE] cannot dereference a value of type f64[mg] that is not a reference; `*` applies "
                 "to a bool, i32, i64, f32 or f64 binding of a pattern on a borrowed value\n")),
    Case("E_TYPE-deref-unsupported-borrowed-scalar", "대여한 원소의 패턴이 묶었지만 아직 받지 않는 타입(u8)의 `*`는 "
         "지원 범위 밖이라고 알린다. 대여 값을 참조가 아니라고 하면 원인을 잘못 가리킨다(#92)",
         "docs/02-syntax.md#26-열거형과-패턴-매칭; compiler/prototype/engine.cpp (check_dereference)",
         "module m;\nenum C { N(u8) }\nfn main() {\n    var all = Vec::<C>::new();\n    all.push(C::N(1));\n"
         "    for c in &all { match c { C::N(n) => { let k: u8 = *n; } } }\n}\n",
         (1, "", "$SRC:6:56: [E_TYPE] dereferencing borrowed `n` of type u8 is not supported yet; `*` reads only a "
                 "bool, i32, i64, f32 or f64 binding of a pattern on a borrowed value\n")),
    Case("E_TYPE-assign-through-deref", "`*r = v`는 지원하지 않는다. 대여한 패턴의 바인딩은 읽기 전용 공유 참조다(#92)",
         "docs/03-safety.md §3.2 2항; compiler/prototype/engine.cpp (check_assign)",
         "module m;\nenum Count { N(i32) }\nfn main() {\n    var all = Vec::<Count>::new();\n    all.push(Count::N(1));\n"
         "    for c in &all { match c { Count::N(n) => { *n = 2; } } }\n}\n",
         (1, "", "$SRC:6:48: [E_TYPE] assignment through `*` is not supported; `*` only reads a bool, i32, i64, f32 "
                 "or f64 binding of a pattern on a borrowed value\n")),
    Case("OK-fn-bound-method-unused-body", "한계: `F: Fn` 콜백 메서드는 클로저 타입이 있어야 특수화하므로 부르지 않으면 "
         "본문을 정의 지점에서 검사하지 않는다. 미선언 이름이 있어도 통과한다(docs/anomalies.md ANO-008의 남은 범위)",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (unspecialized_generic_method)",
         "module m;\nstruct Runner { fn each<F: Fn>(&self, f: F) -> i32 { let q = missing; 1 } }\n"
         "fn main() { let r = Runner {}; }\n",
         (0, "", "")),
    Case("E_TYPE-quantity-poly-non-quantity", "Quantity 제약 자유 함수에 단위 없는 수를 넘기면 E_TYPE으로 거부한다(#33)",
         "docs/03-safety.md#35-단위-타입ucum; compiler/prototype/engine.cpp (specialize_quantity_function)",
         "module m;\nfn scale<Q: Quantity>(a: Q, k: f64) -> Q { a * k }\n"
         "fn main() { let _ = scale(5.0, 2.0); }\n",
         (1, "", "$SRC:3:27: [E_TYPE] type `f64` does not satisfy `Quantity` bound for `Q`\n")),
    Case("OK-quantity-poly-same-and-ratio", "Quantity 제약 자유 함수가 같은 차원의 scale·approx_eq·ratio 호출을 단형화해 실행한다(#33)",
         "docs/03-safety.md#35-단위-타입ucum; compiler/prototype/engine.cpp (specialize_quantity_function)",
         "module m;\n"
         "fn scale<Q: Quantity>(a: Q, k: f64) -> Q { a * k }\n"
         "fn approx_eq<Q: Quantity>(a: Q, b: Q, tol: Q) -> bool { a - b <= tol && b - a <= tol }\n"
         "fn ratio<Q: Quantity>(a: Q, b: Q) -> f64[1] { (a / b) as f64[1] }\n"
         "fn main() {\n"
         "    let doubled: f64[mg] = scale(5.0[mg], 2.0);\n"
         "    let flow: f64[mL/h] = scale(125.0[mL/h], 2.0);\n"
         "    let eq_mass = approx_eq(doubled, 10.0[mg], 0.01[mg]);\n"
         "    let eq_flow = approx_eq(flow, 250.0[mL/h], 0.1[mL/h]);\n"
         "    let r: f64[1] = ratio(doubled, 5.0[mg]);\n"
         "    io::println(f\"{eq_mass} {eq_flow} {r == 2.0[1]}\");\n"
         "}\n",
         (0, "true true true\n", ""), ("run", "run --engine mir")),
    Case("OK-concept-impl-generic-call", "concept 제약과 impl 선언을 만족하는 제네릭 호출이 AST·MIR에서 단형화되어 실행된다(#34)",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (collect_signatures)",
         "module m;\n"
         "concept Identified { fn id(&self) -> i32; }\n"
         "struct Instance { code: i32; }\n"
         "impl Identified for Instance { fn id(&self) -> i32 { self.code } }\n"
         "fn read_id<T: Identified>(item: &T) -> i32 { item.id() }\n"
         "fn main() { let inst = Instance { code: 42 }; io::println(read_id(&inst)); }\n",
         (0, "42\n", ""), ("run", "run --engine mir")),
    Case("E_TYPE-concept-impl-missing-method", "impl 선언에서 concept의 필수 메서드가 빠지면 impl 선언 위치에 진단한다(#34)",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (collect_signatures)",
         "module m;\n"
         "concept Identified { fn id(&self) -> i32; }\n"
         "struct Instance { code: i32; }\n"
         "impl Identified for Instance {}\n"
         "fn main() {}\n",
         (1, "", "$SRC:4:1: [E_TYPE] impl `Identified` for `Instance` is missing required method `id`\n")),
    Case("E_TYPE-concept-impl-return-mismatch", "impl 메서드의 반환 타입이 concept 요구와 다르면 반환 타입 위치에 진단한다(#34)",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (collect_signatures)",
         "module m;\n"
         "concept Identified { fn id(&self) -> i32; }\n"
         "struct Instance { code: str; }\n"
         "impl Identified for Instance { fn id(&self) -> str { self.code } }\n"
         "fn main() {}\n",
         (1, "", "$SRC:4:48: [E_TYPE] method `id` in `impl Identified for Instance` expects return type i32 but got str\n")),
    Case("E_TYPE-concept-bound-not-implemented", "concept을 구현하지 않은 타입을 제네릭 제약 함수에 넘기면 호출 인자 위치에 진단한다(#34)",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (specialize_quantity_function)",
         "module m;\n"
         "concept Identified { fn id(&self) -> i32; }\n"
         "struct Plain { code: i32; }\n"
         "fn read_id<T: Identified>(item: &T) -> i32 { item.id() }\n"
         "fn main() { let p = Plain { code: 7 }; io::println(read_id(&p)); }\n",
         (1, "", "$SRC:5:60: [E_TYPE] type `Plain` does not implement concept `Identified`\n")),
    Case("OK-derive-clone-deterministic", "#[derive(Clone)]이 구조체 복제 메서드를 결정적으로 생성해 AST·MIR에서 실행된다(#29)",
         "docs/02-syntax.md#211-어트리뷰트와-매크로; compiler/prototype/parse.cpp (expand_struct_derives)",
         "module m;\n"
         "#[derive(Clone)]\n"
         "struct Dose { mg: f64[mg]; label: String; }\n"
         "fn main() {\n"
         "    let a = Dose { mg: 5.0[mg], label: String::from(\"bolus\") };\n"
         "    let b = a.clone();\n"
         "    io::println(f\"{a.mg == b.mg} {a.label} {b.label}\");\n"
         "}\n",
         (0, "true bolus bolus\n", ""), ("run", "run --engine mir")),
    Case("E_TYPE-derive-unsupported-name", "지원하지 않는 derive 이름은 원문 #[derive(...)] 위치에서 거부한다(#29)",
         "docs/02-syntax.md#211-어트리뷰트와-매크로; compiler/prototype/engine.cpp (collect_signatures)",
         "module m;\n"
         "#[derive(DicomIod)]\n"
         "struct Slice { id: i32; }\n"
         "fn main() {}\n",
         (1, "", "$SRC:2:10: [E_TYPE] unsupported derive `DicomIod`; currently supported derive is `Clone`\n")),
)

# ----- E_NAME ---------------------------------------------------------------------------------------

NAME_CASES = (
    Case("E_NAME-unknown-name", "선언하지 않은 이름",
         "spec/diagnostics.md (E_NAME); compiler/prototype/engine.cpp:1760", in_main("io::println(dose);"),
         (1, "", "$SRC:3:13: [E_NAME] unknown name `dose`; declare it with `let` or as a parameter before use\n")),
    Case("E_NAME-function-as-value", "함수 이름을 값으로 쓴다",
         "compiler/prototype/engine.cpp:1757", "module m;\nasync fn f() {}\nfn main() { let g = f; }\n",
         (1, "", "$SRC:3:21: [E_NAME] `f` is a function, not a value; call it with `f(...)`\n")),
    Case("E_NAME-unknown-function", "정의하지 않은 함수",
         "compiler/prototype/engine.cpp:2090", in_main("frobnicate(1);"),
         (1, "", "$SRC:3:1: [E_NAME] unknown function `frobnicate`; define it with `fn frobnicate(...)` or check the "
                 "spelling\n")),
    Case("E_NAME-unknown-builtin", "내장 이름 공간의 없는 함수는 내장 함수 목록을 보여 준다",
         "compiler/prototype/engine.cpp:2082", in_main("io::print(1);"),
         (1, "", "$SRC:3:1: [E_NAME] unknown function `io::print`; available builtins include io::println, "
                 "io::read_line, text::field, text::field_count, text::byte_len, text::contains_only, log::info, "
                 "Phi::new, Point3::<Frame>::new, Affine::<From,To>::flip_xy, channel::bounded, AtomicI32::new, "
                 "time::now, time::sleep_until, Cel::from_absolute and DegF::from_absolute\n")),
    Case("E_NAME-unknown-qualifier", "가져오지 않은 한정자는 직접 import를 안내한다",
         "spec/diagnostics.md:55 (한정자가 그 파일의 import가 아니면 E_NAME); compiler/prototype/engine.cpp:2076",
         in_main("lab::run(1);"),
         (1, "", "$SRC:3:1: [E_NAME] unknown function `lab::run`; `lab` is not a built-in namespace, an enum of this "
                 "file or the qualifier of a module imported by this file; a call into another module needs a direct "
                 "import whose last name component is `lab`\n")),
    Case("E_NAME-unknown-qualified-type", "가져오지 않은 한정자의 타입 표기",
         "spec/diagnostics.md:55; compiler/prototype/engine.cpp:661", "module m;\nfn f(x: lab::Sample) {}\nfn main() {}\n",
         (1, "", "$SRC:2:9: [E_NAME] unknown type `lab::Sample`; `lab` is not the qualifier of a module imported by "
                 "this file; a type of another module needs a direct import whose last name component is `lab`\n")),
    Case("E_NAME-unknown-generic-builtin", "제네릭 내장 함수의 없는 멤버",
         "compiler/prototype/engine.cpp:2054", in_main("let p = Point3::<Lps>::make(1.0[mm]);"),
         (1, "", "$SRC:3:9: [E_NAME] unknown function `Point3::<Lps>::make`; available generic builtins are "
                 "Phi::<str>::new, Point3::<Frame>::new and Affine::<From,To>::flip_xy\n")),
    Case("E_NAME-duplicate-function", "같은 이름의 함수는 첫 정의의 행:열을 알려 준다",
         "compiler/prototype/engine.cpp:816", "module m;\nfn f() {}\nfn f() {}\nfn main() {}\n",
         (1, "", "$SRC:3:4: [E_NAME] function `f` is defined more than once (first definition at 2:4); rename or "
                 "remove one of them\n")),
    Case("E_NAME-duplicate-parameter", "같은 이름의 매개변수",
         "compiler/prototype/engine.cpp:826", "module m;\nfn f(a: i32, a: i32) {}\nfn main() {}\n",
         (1, "", "$SRC:2:14: [E_NAME] parameter `a` of `f` is declared twice (first at 2:6); give each parameter a "
                 "distinct name\n")),
    Case("E_NAME-duplicate-binding", "같은 스코프의 두 번째 let",
         "compiler/prototype/engine.cpp:1010", in_main("let a = 1; let a = 2;"),
         (1, "", "$SRC:3:12: [E_NAME] `a` is already declared in `main`; choose a new name for a second binding in "
                 "the same scope\n")),
    Case("E_NAME-no-entry-point", "main이 없는 프로그램은 1:1에서 거부한다(check --library 없이)",
         "docs/usage.md#여러-진단을-한-번에-확인하기 (--library); compiler/prototype/engine.cpp:856",
         "module m;\nfn helper() {}\n",
         (1, "", "$SRC:1:1: [E_NAME] the program has no entry point; add `fn main() { ... }`\n")),
    Case("E_NAME-assert-reserved", "assert는 내장 함수 이름이다",
         "compiler/prototype/engine.cpp:812", "module m;\nfn assert() {}\nfn main() {}\n",
         (1, "", "$SRC:2:4: [E_NAME] `assert` is a built-in function; choose another name\n")),
    Case("E_NAME-duplicate-field", "구조체의 같은 이름 필드",
         "compiler/prototype/engine.cpp:761", "module m;\nstruct S { x: i32; x: i32; }\nfn main() {}\n",
         (1, "", "$SRC:2:20: [E_NAME] duplicate field `x` in `S`\n")),
    Case("E_NAME-builtin-type-name", "내장 타입과 같은 이름의 구조체",
         "compiler/prototype/engine.cpp:775", "module m;\nstruct String { x: i32; }\nfn main() {}\n",
         (1, "", "$SRC:2:8: [E_NAME] type `String` conflicts with a built-in type\n")),
    Case("E_NAME-type-declared-twice", "같은 이름의 타입 두 개",
         "compiler/prototype/engine.cpp:779", "module m;\nstruct S { x: i32; }\nstruct S { y: i32; }\nfn main() {}\n",
         (1, "", "$SRC:3:8: [E_NAME] type `S` is declared twice\n")),
    Case("E_NAME-duplicate-variant", "같은 이름의 변형",
         "compiler/prototype/engine.cpp:793", "module m;\nenum E { A, A }\nfn main() {}\n",
         (1, "", "$SRC:2:13: [E_NAME] duplicate variant `A` in `E`\n")),
    Case("E_NAME-unknown-variant", "없는 변형",
         "compiler/prototype/engine.cpp:1742", "module m;\nenum E { A, B }\nfn main() { let e = E::C; }\n",
         (1, "", "$SRC:3:21: [E_NAME] unknown enum variant `E::C`\n")),
    Case("E_NAME-unknown-pattern-field", "레코드 패턴의 없는 필드",
         "compiler/prototype/engine.cpp:1370",
         "module m;\nenum E { A { x: i32 } }\nfn main() { let e = E::A { x: 1 }; match e { E::A { y } => {} } }\n",
         (1, "", "$SRC:3:53: [E_NAME] unknown pattern field `y`\n")),
    Case("E_NAME-repeated-pattern-field", "레코드 패턴에서 같은 필드를 두 번 쓴다",
         "compiler/prototype/engine.cpp:1372",
         "module m;\nenum E { A { x: i32 } }\nfn main() { let e = E::A { x: 1 }; match e { E::A { x, x } => {} } }\n",
         (1, "", "$SRC:3:56: [E_NAME] repeated pattern field `x`\n")),
    Case("E_NAME-job-priority", "없는 잡 우선순위 등급",
         "examples/cpu_jobs.sal (21:56 주석); compiler/prototype/engine.cpp:1734",
         "module m;\nfn k() -> i32 { 1 }\n"
         "async fn main() { task::scope(async |s| { s.spawn_parallel(k(), task::Priority::Urgent); }).await; }\n",
         (1, "", "$SRC:3:65: [E_NAME] unknown job priority; use task::Priority::Low, Normal or High\n")),
    Case("E_NAME-unknown-struct", "선언하지 않은 구조체 리터럴",
         "compiler/prototype/engine.cpp:1769", in_main("let s = Missing { x: 1 };"),
         (1, "", "$SRC:3:9: [E_NAME] unknown struct `Missing`\n")),
    Case("E_NAME-literal-unknown-field", "구조체 리터럴의 없는 필드",
         "compiler/prototype/engine.cpp:1821", "module m;\nstruct S { x: i32; }\nfn main() { let s = S { x: 1, y: 2 }; }\n",
         (1, "", "$SRC:3:31: [E_NAME] `S` has no field `y`\n")),
    Case("E_NAME-field-initialized-twice", "구조체 리터럴에서 같은 필드를 두 번 초기화한다",
         "compiler/prototype/engine.cpp:1823", "module m;\nstruct S { x: i32; }\nfn main() { let s = S { x: 1, x: 2 }; }\n",
         (1, "", "$SRC:3:31: [E_NAME] field `x` is initialized twice\n")),
    Case("E_NAME-unknown-method", "타입에 없는 메서드",
         "compiler/prototype/engine.cpp:2338", in_main("let x = 1.0; io::println(x.round());"),
         (1, "", "$SRC:3:28: [E_NAME] f64 has no method `.round()`\n")),
    Case("E_NAME-generic-method-unused-body", "한 번도 부르지 않은 제네릭 메서드 본문의 미선언 이름을 정의 지점(그 행)에서 "
         "거부한다. 특수화(호출) 시점에만 검사하면 통과한다(docs/anomalies.md ANO-008)",
         "docs/02-syntax.md#27-컨셉과-제네릭 (제네릭 본문은 정의하는 지점에서 검사한다); compiler/prototype/engine.cpp "
         "(check_generic_definition)",
         "module m;\nstruct Probe { fn echo<T>(&self, v: T) -> T { let x = undeclared_name; v } }\n"
         "fn main() { let probe = Probe {}; }\n",
         (1, "", "$SRC:2:55: [E_NAME] unknown name `undeclared_name`; declare it with `let` or as a parameter before use\n")),
    Case("E_NAME-generic-struct-method-unused-body", "한 번도 구체화하지 않은 제네릭 구조체의 메서드 본문도 정의 지점에서 "
         "검사한다(수신자의 타입 인자로 특수화하는 메서드도 같은 경로다)",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (unspecialized_generic_method)",
         "module m;\nstruct Box<T> { value: T; fn get(&self) -> T { let q = missing; self.value } }\nfn main() {}\n",
         (1, "", "$SRC:2:56: [E_NAME] unknown name `missing`; declare it with `let` or as a parameter before use\n")),
    Case("E_NAME-async-closure-missing-method", "비동기 클로저 안에서 캡처한 지역 값에 선언되지 않은 메서드를 부르면 "
         "소유 캡처 E_TYPE 대신 호출 위치에서 E_NAME을 낸다(docs/anomalies.md ANO-011)",
         "docs/anomalies.md (ANO-011); compiler/prototype/engine.cpp (async_missing_member)",
         "module m;\nstruct Store { id: i32; }\nfn main() {\n    let store = Store { id: 1 };\n"
         "    let h = async |req: i32| { store.put(req).await; };\n}\n",
         (1, "", "$SRC:5:38: [E_NAME] Store has no method `.put()`\n")),
    Case("E_NAME-async-closure-missing-field", "비동기 클로저 안에서 캡처한 지역 값의 없는 필드를 읽으면 소유 캡처 "
         "E_TYPE 대신 필드 위치에서 E_NAME을 낸다(docs/anomalies.md ANO-011)",
         "docs/anomalies.md (ANO-011); compiler/prototype/engine.cpp (async_missing_member)",
         "module m;\nstruct Store { id: i32; }\nfn main() {\n    let store = Store { id: 1 };\n"
         "    let h = async |req: i32| { let n = store.nofield; };\n}\n",
         (1, "", "$SRC:5:46: [E_NAME] `Store` has no field `nofield`\n")),
)

# ----- E_MATCH · E_UNIT · E_SPACE · E_PHI · E_MOVE -------------------------------------------------------

ENUM2 = "module m;\nenum E { A(i32), B(bool) }\n"  # 2행의 열거형. 사례의 main은 3행이다.

MATCH_CASES = (
    Case("E_MATCH-alternative-bindings", "| 대안이 같은 이름을 다른 타입으로 바인딩한다. 두 번째 대안을 가리킨다",
         "spec/diagnostics.md (E_MATCH: 대안의 바인딩 불일치); compiler/prototype/engine.cpp:1449",
         ENUM2 + "fn main() { let e = E::A(1); match e { E::A(x) | E::B(x) => {} } }\n",
         (1, "", "$SRC:3:50: [E_MATCH] match alternatives must bind the same names and types\n")),
    Case("E_MATCH-refutable-for", "for 패턴이 반박 가능하다",
         "compiler/prototype/engine.cpp:1551", ENUM2 + "fn main() { let es = [E::A(1), E::B(true)]; for E::A(x) in es {} }\n",
         (1, "", "$SRC:3:49: [E_MATCH] refutable for pattern: missing E::B. Use `if let` in the loop body to filter "
                 "elements\n")),
    Case("E_MATCH-else-must-exit", "let … else의 실패 블록이 계속 진행할 수 있다",
         "spec/diagnostics.md (E_MATCH: 계속 진행할 수 있는 let … else 실패 블록); compiler/prototype/engine.cpp:1577",
         in_main('let x: i32 = 1; let 1 = x else { io::println("no"); };'),
         (1, "", "$SRC:3:32: [E_MATCH] the `else` block of a pattern binding must exit. Add a return or use `if let`\n")),
    Case("E_MATCH-refutable-let", "else 없는 let 패턴은 반박 불가능해야 한다. i32의 첫 누락값을 보여 준다",
         "spec/diagnostics.md (E_MATCH: else 없는 바인딩의 누락); compiler/prototype/engine.cpp:1580",
         in_main("let x: i32 = 1; let 1 = x;"),
         (1, "", "$SRC:3:21: [E_MATCH] refutable let pattern: missing -2147483648. Add an `else` block that exits\n")),
    Case("E_MATCH-unreachable-arm", "_ 뒤의 분기는 도달할 수 없다",
         "spec/diagnostics.md (E_MATCH: 도달 불가능한 분기); compiler/prototype/engine.cpp:1612",
         in_main("let x: i32 = 1; match x { _ => {}, 1 => {} }"),
         (1, "", "$SRC:3:36: [E_MATCH] unreachable match arm\n")),
    Case("E_MATCH-missing-i32", "i32 match는 첫 누락값(최솟값)을 보고한다",
         "spec/diagnostics.md (E_MATCH: i32에서 첫 누락값); compiler/prototype/engine.cpp:1616",
         in_main("let x: i32 = 1; match x { 0 => {}, 2..=5 => {} }"),
         (1, "", "$SRC:3:17: [E_MATCH] non-exhaustive match: missing -2147483648; add an unguarded arm\n")),
    Case("E_MATCH-missing-bool", "bool match의 누락값",
         "spec/diagnostics.md (E_MATCH: bool에서 첫 누락값); compiler/prototype/engine.cpp:1616",
         in_main("let b = true; match b { true => {} }"),
         (1, "", "$SRC:3:15: [E_MATCH] non-exhaustive match: missing false; add an unguarded arm\n")),
    Case("E_MATCH-missing-variant", "열거형 match의 첫 누락 변형",
         "spec/diagnostics.md (E_MATCH: 열거형에서 첫 누락 변형); compiler/prototype/engine.cpp:1616",
         ENUM2 + "fn main() { let e = E::A(1); match e { E::A(x) => {} } }\n",
         (1, "", "$SRC:3:30: [E_MATCH] non-exhaustive match: missing E::B; add an unguarded arm\n")),
    Case("E_MATCH-missing-string", "문자열 match는 가드 없는 _ 분기를 요구한다",
         "docs/usage.md#문자열-패턴으로-응답-분류하기; compiler/prototype/engine.cpp:1616",
         in_main('let s = "a"; match s { "a" => {} }'),
         (1, "", "$SRC:3:14: [E_MATCH] non-exhaustive match: missing other strings; add an unguarded `_` arm\n")),
    Case("E_MATCH-empty-range", "값이 없는 정수 범위 패턴은 파서가 E_MATCH로 거부한다",
         "spec/diagnostics.md (E_MATCH: 빈 정수 범위); compiler/prototype/parse.cpp:2080",
         in_main("let x: i32 = 1; match x { 3..1 => {}, _ => {} }"),
         (1, "", "$SRC:3:27: [E_MATCH] match range contains no i32 value\n")),
)

UNIT_CASES = (
    Case("E_UNIT-different-dimension", "다른 차원의 덧셈은 두 차원을 이름으로 밝힌다",
         "docs/08-roadmap.md:518 (E_UNIT); compiler/prototype/engine.cpp:2716; compiler/prototype/units.cpp:505",
         in_main("let a = 1.0[mg] + 2.0[s];"),
         (1, "", "$SRC:3:17: [E_UNIT] cannot add f64[mg] and f64[s]; cannot convert f64[s] (time) to f64[mg] (mass): "
                 "the units measure different quantities; convert only between compatible units (e.g. mg to g, mL/h "
                 "to L/h) or multiply/divide by a quantity carrying the missing units\n")),
    Case("E_UNIT-same-dimension-argument", "같은 차원 다른 배율의 인자는 암묵 환산하지 않고 as를 안내한다",
         "examples/prototype.sal:5 주석 (같은 차원이어도 암묵 환산은 없다); compiler/prototype/engine.cpp:1098",
         "module m;\nfn f(x: f64[mg]) {}\nfn main() { f(1.0[g]); }\n",
         (1, "", "$SRC:3:15: [E_UNIT] argument 1 (`x`) of `f` expects f64[mg] but receives f64[g]; both measure the "
                 "same dimension at a different scale and Salus never converts implicitly; convert explicitly with "
                 "`as f64[mg]`\n")),
    Case("E_UNIT-product-dimension", "곱셈 결과의 차원(mass^2)을 표기와 함께 보고한다",
         "docs/08-roadmap.md:518 (곱셈·나눗셈은 같은 기호를 약분한다); compiler/prototype/engine.cpp:1098",
         in_main("let a = 1.0[mg] * 2.0[mg]; let b: f64[mg] = a;"),
         (1, "", "$SRC:3:45: [E_UNIT] let b expects f64[mg] but receives f64[mg.mg]; cannot convert f64[mg.mg] "
                 "(mass^2) to f64[mg] (mass): the units measure different quantities; convert only between compatible "
                 "units (e.g. mg to g, mL/h to L/h) or multiply/divide by a quantity carrying the missing units\n")),
    Case("E_UNIT-bare-operand", "단위 없는 f64와 수량을 더하면 단위를 붙이라고 안내한다",
         "compiler/prototype/engine.cpp:1060", in_main("let x = 1.0[mg] + 2.0;"),
         (1, "", "$SRC:3:17: [E_UNIT] cannot add f64[mg] and f64; a bare f64 carries no unit; write the literal with a "
                 "unit (e.g. 1.0[mg]) or attach one explicitly with `as f64[mg]`\n")),
    Case("E_UNIT-cast-dimension", "as는 같은 차원 안에서만 배율을 바꾼다",
         "docs/08-roadmap.md:518 (as로 같은 차원의 배율을 바꾼다); compiler/prototype/units.cpp:505",
         in_main("let x = 1.0[mg] as f64[s];"),
         (1, "", "$SRC:3:17: [E_UNIT] cannot convert f64[mg] (mass) to f64[s] (time): the units measure different "
                 "quantities; convert only between compatible units (e.g. mg to g, mL/h to L/h) or multiply/divide by "
                 "a quantity carrying the missing units\n")),
    Case("E_UNIT-two-temperature-points", "온도점 두 개는 더할 수 없다",
         "docs/usage.md#절대-온도와-온도-차이-계산하기; compiler/prototype/engine.cpp:2748",
         in_main("let p = 3[Cel] + 4[Cel];"),
         (1, "", "$SRC:3:16: [E_UNIT] cannot add two f64[Cel] temperature points; subtract them to get a f64[K] "
                 "difference, or add a f64[K] difference to one point\n")),
    Case("E_UNIT-temperature-scales", "서로 다른 온도 척도의 점끼리 빼지 않는다",
         "docs/usage.md#절대-온도와-온도-차이-계산하기; compiler/prototype/engine.cpp:2742",
         in_main("let p = 3[Cel] - 4[[degF]];"),
         (1, "", "$SRC:3:16: [E_UNIT] cannot subtract f64[Cel] and f64[[degF]]: the temperature points are on "
                 "different scales and Salus never converts implicitly; convert one explicitly with `as f64[Cel]`\n")),
    Case("E_UNIT-difference-minus-point", "차이에서 온도점을 뺄 수 없다",
         "compiler/prototype/engine.cpp:2756", in_main("let d = 2[K] - 3[Cel];"),
         (1, "", "$SRC:3:14: [E_UNIT] cannot subtract temperature point f64[Cel] from f64[K]; only `point - point` "
                 "and `point - f64[K]` are defined\n")),
    Case("E_UNIT-negate-point", "계산된 온도점은 부호를 바꿀 수 없다",
         "compiler/prototype/engine.cpp:2581", in_main("let p = 3[Cel]; let q = -p;"),
         (1, "", "$SRC:3:25: [E_UNIT] unary `-` cannot negate a computed f64[Cel] temperature point; write a negative "
                 "point as a literal (e.g. -40[Cel]), or subtract points to get a f64[K] difference and negate that\n")),
    Case("E_UNIT-scale-point", "온도점은 곱하거나 나눌 수 없다",
         "compiler/prototype/units.cpp:459", in_main("let p = 3[Cel]; let q = p * 2;"),
         (1, "", "$SRC:3:27: [E_UNIT] cannot multiply or divide a temperature point; use K or [degR] for differences "
                 "and rates\n")),
    Case("E_UNIT-from-absolute-bare", "from_absolute는 단위 있는 비율 온도를 받는다",
         "compiler/prototype/engine.cpp:2220", in_main("let p = Cel::from_absolute(3.0);"),
         (1, "", "$SRC:3:28: [E_UNIT] `Cel::from_absolute` expects a ratio temperature quantity but receives a bare "
                 "f64 without a unit; write the value with its unit, e.g. 310.15[K]\n")),
    Case("E_UNIT-field-erases-dimensionless", "무차원 수량을 f64 필드에 넣으면 단위가 사라진다",
         "compiler/prototype/engine.cpp:1832", "module m;\nstruct S { r: f64; }\nfn main() { let s = S { r: 0.5[1] }; }\n",
         (1, "", "$SRC:3:28: [E_UNIT] declare field `r` as f64[1] to retain its unit\n")),
    Case("E_UNIT-assignment-erases-dimensionless", "무차원 수량을 f64 var에 대입하면 단위가 사라진다",
         "compiler/prototype/engine.cpp:2605", in_main("var x: f64 = 1.0; x = 0.5[1];"),
         (1, "", "$SRC:3:21: [E_UNIT] assignment to `x` would erase a dimensionless unit; declare the binding as f64[1]\n")),
    Case("E_UNIT-array-erases-dimensionless", "무차원 원소 배열을 [f64; N] 매개변수로 넘기면 거부한다",
         "docs/usage.md:892 (원소 타입을 f64[1]로 선언한다); compiler/prototype/engine.cpp:1154",
         "module m;\nfn f(xs: [f64; 1]) {}\nfn main() { f([0.5[1]]); }\n",
         (1, "", "$SRC:3:15: [E_UNIT] argument 1 (`xs`) of `f` would erase the array element's dimensionless unit; "
                 "declare the element type as f64[1]\n")),
    Case("E_UNIT-quantity-poly-dimension-mismatch", "Quantity 제약 자유 함수에 서로 다른 차원의 인자를 섞으면 E_UNIT으로 거부한다(#33)",
         "docs/03-safety.md#35-단위-타입ucum; compiler/prototype/engine.cpp (specialize_quantity_function)",
         "module m;\nfn approx_eq<Q: Quantity>(a: Q, b: Q, tol: Q) -> bool { a - b <= tol && b - a <= tol }\n"
         "fn main() { let _ = approx_eq(5.0[mg], 5.0[mL], 0.1[mg]); }\n",
         (1, "", "$SRC:3:40: [E_UNIT] argument 2 (`b`) of `approx_eq` expects f64[mg] but receives f64[mL]; cannot "
                 "convert f64[mL] (length^3) to f64[mg] (mass): the units measure different quantities; convert only "
                 "between compatible units (e.g. mg to g, mL/h to L/h) or multiply/divide by a quantity carrying the "
                 "missing units\n")),
    Case("E_UNIT-quantity-poly-return-mismatch", "Quantity 제약 자유 함수의 반환 단위를 다른 차원 타입에 대입하면 E_UNIT으로 거부한다(#33)",
         "docs/03-safety.md#35-단위-타입ucum; compiler/prototype/engine.cpp (specialize_quantity_function)",
         "module m;\nfn scale<Q: Quantity>(a: Q, k: f64) -> Q { a * k }\n"
         "fn main() { let bad: f64[mL] = scale(5.0[mg], 2.0); let _ = bad; }\n",
         (1, "", "$SRC:3:32: [E_UNIT] let bad expects f64[mL] but receives f64[mg]; cannot convert f64[mg] (mass) to "
                 "f64[mL] (length^3): the units measure different quantities; convert only between compatible units "
                 "(e.g. mg to g, mL/h to L/h) or multiply/divide by a quantity carrying the missing units\n")),
)

POINTS = "let a = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]); let b = Point3::<Ras>::new(1.0[mm], 2.0[mm], 3.0[mm]); "

SPACE_CASES = (
    Case("E_SPACE-distance-frames", "다른 좌표계 사이의 거리는 변환을 안내한다",
         "docs/08-roadmap.md:519 (E_SPACE); compiler/prototype/engine.cpp:2321", in_main(POINTS + "io::println(a.distance(b));"),
         (1, "", "$SRC:3:134: [E_SPACE] cannot measure distance between Point3<Lps> and Point3<Ras>; transform one "
                 "point explicitly first, e.g. `Affine::<Ras,Lps>::flip_xy() * point`\n")),
    Case("E_SPACE-argument-frame", "다른 좌표계의 점을 인자로 넘긴다",
         "compiler/prototype/engine.cpp:1102",
         "module m;\nfn f(p: Point3<Lps>) {}\nfn main() { f(Point3::<Ras>::new(1.0[mm], 2.0[mm], 3.0[mm])); }\n",
         (1, "", "$SRC:3:15: [E_SPACE] argument 1 (`p`) of `f` expects Point3<Lps> but receives Point3<Ras>; transform "
                 "it explicitly, e.g. `Affine::<Ras,Lps>::flip_xy() * point`\n")),
    Case("E_SPACE-transform-wrong-source", "변환의 출발 좌표계가 점과 다르면 거부하고, 점이 이미 목적 좌표계에 있다는 것과 "
         "점의 좌표계에서 출발하는 변환(`Affine::<Lps,Ras>::flip_xy()`)을 안내한다. 두 안내는 모두 검사를 통과한다"
         "(OK-transform-wrong-source-hints). 예전 안내 `Affine::<Lps,Lps>::flip_xy()`는 자기 자신으로 가는 변환이라 "
         "E_SPACE-affine-self-map으로 거부됐다(docs/anomalies.md ANO-009)",
         "compiler/prototype/engine.cpp (Affine * Point의 frame_name(right.frame), frame_name(left.frame)); "
         "E_SPACE-affine-self-map",
         in_main("let t = Affine::<Ras, Lps>::flip_xy(); let p = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]); "
                 "let q = t * p;"),
         (1, "", "$SRC:3:105: [E_SPACE] Affine<Ras,Lps> transforms points in Ras but the point is Point3<Lps>; the point "
                 "is already in Lps, so drop the transform, or use `Affine::<Lps,Ras>::flip_xy()` to convert it into Ras\n")),
    Case("OK-transform-wrong-source-hints", "E_SPACE-transform-wrong-source의 두 안내를 따른 소스(변환을 빼거나 "
         "`Affine::<Lps,Ras>::flip_xy()`로 바꾼 소스)가 네 명령에서 모두 출력 없이 통과한다. 안내가 다시 거부되는 변환을 가리키면 "
         "실패한다(docs/anomalies.md ANO-009)",
         "compiler/prototype/engine.cpp (Affine * Point); E_SPACE-transform-wrong-source",
         in_main("let p = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]); let q = p; "
                 "let r = Affine::<Lps, Ras>::flip_xy() * p;"),
         (0, "", "")),
    Case("E_SPACE-mixed-operator", "다른 좌표계의 점끼리 빼지 않는다",
         "compiler/prototype/engine.cpp:2686", in_main(POINTS + "let c = a - b;"),
         (1, "", "$SRC:3:121: [E_SPACE] operator `-` mixes Point3<Lps> and Point3<Ras>; points from different frames "
                 "must be transformed explicitly, e.g. with Affine::<From,To>::flip_xy()\n")),
    Case("E_SPACE-relabel-point", "as로 점의 좌표계 이름만 바꿀 수 없다",
         "compiler/prototype/engine.cpp:2943",
         in_main("let a = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]); let b = a as Point3<Ras>;"),
         (1, "", "$SRC:3:66: [E_SPACE] `as` cannot relabel Point3<Lps> as Point3<Ras>; transform it explicitly with "
                 "`Affine::<Lps,Ras>::flip_xy() * point`\n")),
    Case("E_SPACE-relabel-transform", "as로 변환의 방향을 바꿀 수 없다",
         "compiler/prototype/engine.cpp:2953",
         in_main("let t = Affine::<Ras, Lps>::flip_xy(); let u = t as Affine<Lps, Ras>;"),
         (1, "", "$SRC:3:50: [E_SPACE] `as` cannot relabel Affine<Ras,Lps> as Affine<Lps,Ras>; construct the intended "
                 "transform directly\n")),
    Case("E_SPACE-affine-self-map", "자기 자신으로 가는 flip_xy 생성을 거부한다",
         "compiler/prototype/engine.cpp:2044", in_main("let t = Affine::<Lps, Lps>::flip_xy();"),
         (1, "", "$SRC:3:9: [E_SPACE] `Affine::<Lps,Lps>::flip_xy` would map a frame onto itself; flip_xy converts "
                 "between different frames, e.g. Affine::<Ras,Lps>::flip_xy() or Affine::<Lps,Ras>::flip_xy()\n")),
    Case("E_SPACE-affine-self-type", "자기 자신으로 가는 Affine 타입 표기를 거부한다(E_MIR 도달 불가 근거)",
         "compiler/prototype/engine.cpp:415; compiler/prototype/mir_lower.cpp:53",
         "module m;\nfn f(t: Affine<Ras, Ras>) {}\nfn main() {}\n",
         (1, "", "$SRC:2:9: [E_SPACE] Affine<Ras,Ras> would map a frame onto itself; flip_xy transforms between "
                 "different frames, e.g. Affine<Ras,Lps> or Affine<Lps,Ras>\n")),
)

PHI = 'let id = Phi::new("SYN-1"); '  # 보호된 합성 식별자(3행 1~28열)

PHI_CASES = (
    Case("E_PHI-println", "보호 값을 직접 출력하지 않는다",
         "docs/08-roadmap.md:520 (E_PHI); compiler/prototype/engine.cpp:1916", in_main(PHI + "io::println(id);"),
         (1, "", "$SRC:3:41: [E_PHI] `io::println` would output protected Phi<str>; remove the protected value from "
                 "the output\n")),
    Case("E_PHI-format-hole", "f-문자열 보간에 보호 값을 넣지 않는다",
         "docs/usage.md:544; compiler/prototype/engine.cpp:1879", in_main(PHI + 'log::info(f"patient {id}");'),
         (1, "", "$SRC:3:50: [E_PHI] f-string placeholder would render protected Phi<str> as text; remove the "
                 "protected value from the message\n")),
    Case("E_PHI-plain-parameter", "보호 값을 str 매개변수로 넘기지 않는다",
         "compiler/prototype/engine.cpp:1090", "module m;\nfn f(s: str) {}\nfn main() { f(Phi::new(\"SYN-1\")); }\n",
         (1, "", "$SRC:3:15: [E_PHI] argument 1 (`s`) of `f` expects unprotected str but receives protected Phi<str>; "
                 "this would leak patient data, so keep the value protected\n")),
    Case("E_PHI-text-builtin", "text:: 연산에 보호 값을 넘기지 않는다",
         "spec/diagnostics.md:34; compiler/prototype/engine.cpp:1090", in_main('let n = text::byte_len(Phi::new("SYN-1"));'),
         (1, "", "$SRC:3:24: [E_PHI] argument 1 of `text::byte_len` expects unprotected str but receives protected "
                 "Phi<str>; this would leak patient data, so keep the value protected\n")),
    Case("E_PHI-if-branches", "if의 한 분기만 보호 값이면 else 분기를 가리킨다",
         "compiler/prototype/engine.cpp:1337", in_main(PHI + 'let s = if true { id } else { "plain" };'),
         (1, "", "$SRC:3:57: [E_PHI] both branches of an `if` must keep patient data protected\n")),
    Case("E_PHI-match-subject", "보호 값을 match로 검사하지 않는다",
         "compiler/prototype/engine.cpp:1594", in_main(PHI + "match id { _ => {} }"),
         (1, "", "$SRC:3:35: [E_PHI] match cannot inspect a protected subject\n")),
    Case("E_PHI-literal-pattern", "보호 값을 리터럴 패턴으로 검사하지 않는다",
         "docs/usage.md:725; compiler/prototype/engine.cpp:1487", in_main(PHI + 'if let "x" = id {}'),
         (1, "", "$SRC:3:36: [E_PHI] a pattern cannot inspect a protected value\n")),
    Case("E_PHI-method", "보호 값에는 clone 외의 메서드가 없다",
         "compiler/prototype/engine.cpp:2334", in_main(PHI + "let n = id.len();"),
         (1, "", "$SRC:3:40: [E_PHI] Phi<str> has no method `.len()`; protected patient data cannot be extracted or "
                 "inspected, only cloned\n")),
    Case("E_PHI-comparison", "보호 값을 비교하지 않는다",
         "compiler/prototype/engine.cpp:2642", in_main(PHI + 'let b = id == "x";'),
         (1, "", "$SRC:3:40: [E_PHI] operator `==` cannot be applied to protected Phi<str>; patient data must stay "
                 "opaque, remove it from the computation\n")),
    Case("E_PHI-unary", "보호 값에 산술을 적용하지 않는다",
         "compiler/prototype/engine.cpp:2570", in_main(PHI + "let c = -id;"),
         (1, "", "$SRC:3:37: [E_PHI] arithmetic on protected Phi<str> is not allowed; patient data must stay opaque\n")),
    Case("E_PHI-array-mix", "배열 원소의 보호 여부가 섞이면 거부한다",
         "compiler/prototype/engine.cpp:2832", in_main('let xs = [Phi::new("SYN-1"), "plain"];'),
         (1, "", "$SRC:3:30: [E_PHI] all elements of an array must keep patient data protected\n")),
    Case("E_PHI-cast", "as로 보호를 벗기지 않는다",
         "compiler/prototype/engine.cpp:2894", in_main(PHI + "let s = id as str;"),
         (1, "", "$SRC:3:40: [E_PHI] casting protected Phi<str> to str would expose patient data; keep it protected\n")),
    Case("E_PHI-index", "보호 값에 첨자를 쓰지 않는다",
         "compiler/prototype/engine.cpp:2857", in_main(PHI + "let c = id[0];"),
         (1, "", "$SRC:3:39: [E_PHI] protected Phi<str> cannot be indexed; patient data cannot be extracted or "
                 "inspected\n")),
    Case("E_PHI-from-absolute", "온도 변환에 보호 값을 넘기지 않는다",
         "compiler/prototype/engine.cpp:2210", in_main('let p = Cel::from_absolute(Phi::new("SYN-1"));'),
         (1, "", "$SRC:3:28: [E_PHI] `Cel::from_absolute` expects an unprotected ratio temperature but receives "
                 "protected Phi<str>; patient data must stay opaque\n")),
)

MOVE_CASES = (
    Case("E_BORROW-deref-move-out-of-borrow", "대여한 원소의 패턴이 묶은 이동 전용 값(소멸자가 있는 구조체)은 `*`로 꺼내 옮길 "
         "수 없다. 받으면 같은 값의 소멸자가 두 번 돈다(#92)",
         "docs/03-safety.md §3.2 1·2항; compiler/prototype/engine.cpp (check_dereference)",
         GUARD + "enum Slot { Held(G) }\nfn main() {\n    var slots = Vec::<Slot>::new();\n"
         "    slots.push(Slot::Held(G { label: \"a\" }));\n"
         "    for s in &slots { match s { Slot::Held(g) => { let taken = *g; } } }\n}\n",
         (1, "", "$SRC:7:64: [E_BORROW] cannot move `g` (&G) out of a shared borrow with `*`; only a bool, i32, i64, f32 or "
                 "f64 value bound by a pattern on a borrowed value can be dereferenced\n")),
    Case("E_BORROW-deref-borrowed-string", "대여한 원소의 패턴이 묶은 `String` 페이로드는 `*`로 꺼내 옮길 수 없고, "
         "진단은 원래 타입 String을 적는다. 받으면 같은 문자열 버퍼를 두 소유자가 해제한다(#92)",
         "docs/03-safety.md §3.2 1·2항; compiler/prototype/engine.cpp (check_dereference)",
         "module m;\nenum Note { Text(String) }\nfn main() {\n    var all = Vec::<Note>::new();\n"
         "    all.push(Note::Text(String::from(\"x\")));\n"
         "    for n in &all { match n { Note::Text(s) => { let t = *s; } } }\n}\n",
         (1, "", "$SRC:6:58: [E_BORROW] cannot move `s` (String) out of a shared borrow with `*`; only a bool, i32, i64, "
                 "f32 or f64 value bound by a pattern on a borrowed value can be dereferenced\n")),
    Case("E_LIFETIME-local-string-return", "지역 String의 대여 반환을 원본 & 위치에서 거부한다",
         "docs/03-safety.md §3.2", 'module m;\nfn label() -> &str {\n    let s = String::from("x");\n    &s\n}\nfn main() {}\n',
         (1, "", "$SRC:4:5: [E_LIFETIME] borrow of `s` outlives its local String owner. "
          "Return an owned String or keep the borrow within its owner's scope\n")),
    Case("E_BORROW-live-string-loan", "공유 대여 중인 String의 이동을 거부한다", "spec/claims.md CL-31",
         in_main('    let owner = String::from("x");\n    let view = &owner;\n    let moved = owner;\n    io::println(view);'),
         (1, "", "$SRC:5:17: [E_BORROW] cannot change 'owner' while a shared string reference is live\n")),
    Case("E_MOVE-use-after-move", "이동한 값을 다시 쓰면 두 번째 사용을 가리킨다",
         "spec/diagnostics.md (E_MOVE); examples/guards.sal:15 주석; compiler/prototype/ownership.cpp:475",
         GUARD + "fn take(g: G) {}\nfn main() { let g = G { label: \"a\" }; take(g); take(g); }\n",
         (1, "", "$SRC:4:53: [E_MOVE] use of moved value 'g'\n")),
    Case("E_MOVE-conditional-move", "조건부 이동 뒤의 사용",
         "spec/diagnostics.md (E_MOVE: 조건부·부분 이동); compiler/prototype/ownership.cpp:475",
         GUARD + "fn take(g: G) {}\nfn main() { let g = G { label: \"a\" }; if true { take(g); } take(g); }\n",
         (1, "", "$SRC:4:65: [E_MOVE] use of moved value 'g'\n")),
    Case("E_MOVE-partial-move", "필드 하나를 이동한 뒤 전체를 쓴다",
         "spec/diagnostics.md (E_MOVE: 부분 이동); compiler/prototype/ownership.cpp:472",
         GUARD + "struct Pair { a: G; b: G; }\nfn take(g: G) {}\nfn use_pair(p: Pair) {}\n"
         "fn main() { let p = Pair { a: G { label: \"a\" }, b: G { label: \"b\" } }; take(p.a); use_pair(p); }\n",
         (1, "", "$SRC:6:92: [E_MOVE] use of partially moved value 'p': field 'p.a' was moved\n")),
    Case("E_MOVE-loop-move", "루프 안의 이동은 두 번 일어날 수 있다",
         "compiler/prototype/ownership.cpp:362",
         GUARD + "fn take(g: G) {}\nfn main() { let g = G { label: \"a\" }; var i: i32 = 0; while i < 2 { take(g); i += 1; } }\n",
         (1, "", "$SRC:4:55: [E_MOVE] loop may move 'g' more than once\n")),
    Case("E_MOVE-destructor-field", "소멸자가 있는 구조체에서 소유 필드를 꺼내지 않는다",
         "spec/diagnostics.md (E_MOVE: 소멸자가 있는 구조체에서 소유한 필드를 꺼내는 식); compiler/prototype/ownership.cpp:485",
         GUARD + "struct W { g: G; ~W() { trace::audit(\"w\"); } }\nfn take(g: G) {}\n"
         "fn main() { let w = W { g: G { label: \"a\" } }; take(w.g); }\n",
         (1, "", "$SRC:5:55: [E_MOVE] cannot move field 'w.g' out of a value whose type has a destructor\n")),
    Case("E_MOVE-borrowed-self", "소멸자의 self는 빌린 값이라 필드를 이동할 수 없다",
         "compiler/prototype/ownership.cpp:482",
         GUARD + "fn take(g: G) {}\nstruct W { g: G; ~W() { take(self.g); } }\nfn main() {}\n",
         (1, "", "$SRC:4:35: [E_MOVE] cannot move 'self.g': it is only borrowed here\n")),
    Case("E_MOVE-indexed-element", "배열 첨자로 이동 전용 원소를 꺼내지 않는다",
         "compiler/prototype/ownership.cpp:203", GUARD + "fn main() { let gs = [G { label: \"a\" }]; let g = gs[0]; }\n",
         (1, "", "$SRC:3:52: [E_MOVE] cannot move a non-Copy element out of an indexed array; move the whole array instead\n")),
    Case("E_MOVE-indexed-field", "배열 원소의 이동 전용 필드를 꺼내지 않는다",
         "compiler/prototype/ownership.cpp:455",
         GUARD + "struct H { g: G; }\nfn take(g: G) {}\nfn main() { let hs = [H { g: G { label: \"a\" } }]; take(hs[0].g); }\n",
         (1, "", "$SRC:5:62: [E_MOVE] cannot move field 'g' out of an indexed array element\n")),
    Case("E_MOVE-clone", "이동 전용 값은 복제할 수 없다",
         "compiler/prototype/engine.cpp:2303", GUARD + "fn main() { let g = G { label: \"a\" }; let h = g.clone(); }\n",
         (1, "", "$SRC:3:49: [E_MOVE] cannot clone move-only G\n")),
    Case("E_MOVE-spawn-argument", "spawn한 태스크에는 이동 전용 값을 넘기지 않는다",
         "compiler/prototype/engine.cpp:2530",
         GUARD + "async fn w(g: G) {}\n"
         "async fn main() { let g = G { label: \"a\" }; task::scope(async |s| { s.spawn(w(g)); }).await; }\n",
         (1, "", "$SRC:4:79: [E_MOVE] cannot pass move-only G to a spawned task; spawned tasks receive copies only\n")),
    Case("E_MOVE-array-repeat", "[값; N] 반복은 이동 전용 값을 복사해야 하므로 거부한다",
         "compiler/prototype/engine.cpp:2842", GUARD + "fn main() { let gs = [G { label: \"a\" }; 2]; }\n",
         (1, "", "$SRC:3:22: [E_MOVE] array repetition would copy move-only G\n")),
)

# ----- 로컬 모듈(E_MODULE_* 와 모듈 경계의 E_NAME·E_TYPE·E_RUNTIME) --------------------------------------
# 시작 소스는 $DIR/app.sal이고 모듈 파일은 그 옆의 lib/ 아래에 둔다(spec/diagnostics.md:44).

UTIL_SHOWN = ("lib/util.sal", "module lib.util;\nexport fn shown() {}\n")
FAN_1023 = fan_out(1023)
FAN_1024 = fan_out(1024)

MODULE_CASES = (
    Case("E_MODULE_NOT_FOUND-missing-file", "없는 모듈은 import 이름 위치에서 찾은 경로를 보여 준다",
         "spec/diagnostics.md:48", "module app;\nimport lib.missing;\nfn main() {}\n",
         (1, "", "$SRC:2:8: [E_MODULE_NOT_FOUND] cannot read module `lib.missing` from `$DIR/lib/missing.sal`; "
                 "local modules are found relative to the directory of the entry source\n"), name="app.sal"),
    Case("E_MODULE_NAME-case-differs", "가져온 파일의 module 이름이 대소문자만 달라도 그 파일의 선언 위치를 가리킨다",
         "spec/diagnostics.md:49", "module app;\nimport lib.util;\nfn main() {}\n",
         (1, "", "$DIR/lib/util.sal:1:8: [E_MODULE_NAME] this file is imported as `lib.util` and must declare "
                 "`module lib.util;`, not `module lib.Util;`\n"),
         files=(("lib/util.sal", "module lib.Util;\nexport fn f() {}\n"),), name="app.sal"),
    Case("E_MODULE_CYCLE-between-modules", "두 모듈의 순환은 순환을 닫는 import와 경로를 보여 준다",
         "spec/diagnostics.md:50", "module app;\nimport lib.a;\nfn main() {}\n",
         (1, "", "$DIR/lib/b.sal:2:8: [E_MODULE_CYCLE] import cycle `lib.a` -> `lib.b` -> `lib.a`; move the shared "
                 "functions into a module that both can import\n"),
         files=(("lib/a.sal", "module lib.a;\nimport lib.b;\nexport fn f() {}\n"),
                ("lib/b.sal", "module lib.b;\nimport lib.a;\nexport fn g() {}\n")), name="app.sal"),
    Case("E_MODULE_CYCLE-entry-module", "시작 소스의 모듈 이름을 가져와도 순환이다",
         "spec/diagnostics.md:50 (시작 소스의 모듈 이름을 가져오는 경우도 순환)", "module app;\nimport lib.a;\nfn main() {}\n",
         (1, "", "$DIR/lib/a.sal:2:8: [E_MODULE_CYCLE] import cycle `app` -> `lib.a` -> `app`; move the shared functions "
                 "into a module that both can import\n"),
         files=(("lib/a.sal", "module lib.a;\nimport app;\nexport fn f() {}\n"),), name="app.sal"),
    Case("E_MODULE_QUALIFIER-reused", "두 import의 마지막 성분이 같으면 앞 import의 행을 알려 준다",
         "spec/diagnostics.md:51", "module app;\nimport x.util;\nimport y.util;\nfn main() {}\n",
         (1, "", "$SRC:3:8: [E_MODULE_QUALIFIER] `import y.util;` reuses the qualifier `util` of `import x.util;` on "
                 "line 2; choose a distinct local import alias with `as`\n"),
         files=(("x/util.sal", "module x.util;\nexport fn f() {}\n"), ("y/util.sal", "module y.util;\nexport fn f() {}\n")),
         name="app.sal"),
    Case("E_MODULE_QUALIFIER-builtin-namespace", "한정자가 내장 이름 공간(io)이면 파일을 읽기 전에 거부한다",
         "spec/diagnostics.md:51", "module app;\nimport lib.io;\nfn main() {}\n",
         (1, "", "$SRC:2:8: [E_MODULE_QUALIFIER] the qualifier `io` of local module `lib.io` is a built-in namespace; "
                 "choose another import alias with `as`\n"), name="app.sal"),
    Case("E_MODULE_QUALIFIER-local-type", "한정자가 같은 파일의 구조체 이름과 같다",
         "spec/diagnostics.md:51", "module app;\nimport lib.sample;\nstruct sample { x: i32; }\nfn main() {}\n",
         (1, "", "$SRC:2:8: [E_MODULE_QUALIFIER] the qualifier `sample` of `import lib.sample;` is also a struct or "
                 "enum declared in this file; choose another import alias with `as`\n"),
         files=(("lib/sample.sal", "module lib.sample;\nexport fn f() {}\n"),), name="app.sal"),
    Case("E_MODULE_QUALIFIER-alias-reused", "별칭이 겹치면 두 선언과 별칭 토큰을 가리킨다",
         "spec/diagnostics.md:53", "module app;\nimport x.util as chosen;\nimport y.util as chosen;\nfn main() {}\n",
         (1, "", "$SRC:3:18: [E_MODULE_QUALIFIER] `import y.util as chosen;` reuses the qualifier `chosen` of "
                 "`import x.util as chosen;` on line 2; choose a distinct local import alias with `as`\n"),
         files=(("x/util.sal", "module x.util;\nexport fn f() {}\n"),), name="app.sal"),
    Case("E_MODULE_QUALIFIER-alias-matches-default", "별칭이 앞의 기본 한정자와 겹친다",
         "spec/diagnostics.md:53", "module app;\nimport x.util;\nimport y.rate as util;\nfn main() {}\n",
         (1, "", "$SRC:3:18: [E_MODULE_QUALIFIER] `import y.rate as util;` reuses the qualifier `util` of "
                 "`import x.util;` on line 2; choose a distinct local import alias with `as`\n"),
         files=(("x/util.sal", "module x.util;\nexport fn f() {}\n"),), name="app.sal"),
    Case("E_MODULE_QUALIFIER-alias-builtin", "별칭은 내장 이름 공간을 가릴 수 없다",
         "spec/diagnostics.md:53", "module app;\nimport lib.util as io;\nfn main() {}\n",
         (1, "", "$SRC:2:20: [E_MODULE_QUALIFIER] the qualifier `io` of local module `lib.util` is a built-in namespace; "
                 "choose another import alias with `as`\n"), name="app.sal"),
    Case("E_MODULE_QUALIFIER-alias-type", "별칭은 로컬 열거형 이름과 충돌할 수 없다",
         "spec/diagnostics.md:53", "module app;\nimport lib.util as Mode;\nenum Mode { On }\nfn main() {}\n",
         (1, "", "$SRC:2:20: [E_MODULE_QUALIFIER] the qualifier `Mode` of `import lib.util as Mode;` is also a struct "
                 "or enum declared in this file; choose another import alias with `as`\n"), name="app.sal"),
    Case("E_MODULE_UNSUPPORTED-library-alias", "내장 라이브러리에는 별칭을 붙일 수 없다",
         "spec/diagnostics.md:55", "module app;\nimport std.io as console;\nfn main() {}\n",
         (1, "", "$SRC:2:18: [E_MODULE_UNSUPPORTED] import aliases are only supported for local modules\n"), name="app.sal"),
    Case("E_MODULE_UNSUPPORTED-library-reexport", "내장 라이브러리의 이름을 로컬 재수출로 공개할 수 없다",
         "spec/diagnostics.md (로컬 모듈 진단)", "module app;\nexport import std.io.{println};\nfn main() {}\n",
         (1, "", "$SRC:2:15: [E_MODULE_UNSUPPORTED] re-exports are only supported for local modules\n"), name="app.sal"),
    Case("E_MODULE_PRIVATE-reexport", "재수출하려는 비공개 이름을 가리킨다",
         "spec/diagnostics.md (로컬 모듈 진단)", "module app;\nexport import lib.util.{hidden};\nfn main() {}\n",
         (1, "", "$SRC:2:25: [E_MODULE_PRIVATE] `hidden` is private to module `lib.util` and cannot be re-exported\n"),
         files=(("lib/util.sal", "module lib.util;\nfn hidden() {}\n"),), name="app.sal"),
    Case("E_NAME-reexport-missing-member", "대상 모듈에 없는 재수출 이름을 가리킨다",
         "spec/diagnostics.md (로컬 모듈 진단)", "module app;\nexport import lib.util.{missing};\nfn main() {}\n",
         (1, "", "$SRC:2:25: [E_NAME] module `lib.util` has no member `missing` to re-export\n"),
         files=(UTIL_SHOWN,), name="app.sal"),
    Case("E_NAME-reexport-name-collision", "로컬 선언과 겹치는 재수출의 공개 별칭을 가리킨다",
         "spec/diagnostics.md (로컬 모듈 진단)", "module app;\nexport import lib.util.{shown as main};\nfn main() {}\n",
         (1, "", "$SRC:2:34: [E_NAME] re-export `main` conflicts with another declaration in this module\n"),
         files=(UTIL_SHOWN,), name="app.sal"),
    Case("E_MODULE_PRIVATE-function", "export하지 않은 함수 호출",
         "spec/diagnostics.md:52", "module app;\nimport lib.util;\nfn main() { util::hidden(); }\n",
         (1, "", "$SRC:3:13: [E_MODULE_PRIVATE] `hidden` is private to module `lib.util`; declare it `export fn hidden` "
                 "to call it from another module\n"),
         files=(("lib/util.sal", "module lib.util;\nfn hidden() {}\nexport fn shown() {}\n"),), name="app.sal"),
    Case("E_MODULE_PRIVATE-type", "export하지 않은 구조체를 타입 표기에 쓴다",
         "spec/diagnostics.md:52", "module app;\nimport lib.util;\nfn f(s: util::Sample) {}\nfn main() {}\n",
         (1, "", "$SRC:3:9: [E_MODULE_PRIVATE] `Sample` is private to module `lib.util`; declare it `export struct "
                 "Sample` to use it from another module\n"),
         files=(("lib/util.sal", "module lib.util;\nstruct Sample { x: i32; }\nexport fn shown() {}\n"),), name="app.sal"),
    Case("E_MODULE_PRIVATE-field-read", "다른 모듈 구조체의 비공개 필드를 읽는다",
         "spec/diagnostics.md:52", "module app;\nimport lib.util;\nfn main() { let s = util::make(); io::println(s.secret); }\n",
         (1, "", "$SRC:3:49: [E_MODULE_PRIVATE] field `secret` of `util::Sample` is private to its module; the module "
                 "must declare it `export secret: ...` to let other modules read it\n"),
         files=(("lib/util.sal", "module lib.util;\nexport struct Sample { export id: i32; secret: i32; }\n"
                                 "export fn make() -> Sample { Sample { id: 1, secret: 2 } }\n"),), name="app.sal"),
    Case("E_MODULE_PRIVATE-literal", "비공개 필드가 있는 구조체를 리터럴로 만든다",
         "spec/diagnostics.md:52", "module app;\nimport lib.util;\nfn main() { let s = util::Sample { id: 1, secret: 2 }; }\n",
         (1, "", "$SRC:3:21: [E_MODULE_PRIVATE] `util::Sample` has the private field `secret`, so only module `lib.util` "
                 "can construct it; call a function that the module exports\n"),
         files=(("lib/util.sal", "module lib.util;\nexport struct Sample { export id: i32; secret: i32; }\n"),),
         name="app.sal"),
    Case("E_MODULE_PRIVATE-exposed-result", "공개 함수의 결과가 비공개 타입이면 모듈 밖에서 그 값이 되는 호출을 가리킨다",
         "spec/diagnostics.md:52 (비공개 타입이 공개 함수의 결과를 거쳐 모듈 밖의 값이 되는 위치)",
         "module app;\nimport lib.util;\nfn main() { let s = util::make(); }\n",
         (1, "", "$SRC:3:21: [E_MODULE_PRIVATE] the result of `util::make` exposes `lib.util::Hidden`, whose struct is "
                 "private to its module; the module must declare `export struct Hidden` or keep such values inside "
                 "the module\n"),
         files=(("lib/util.sal", "module lib.util;\nstruct Hidden { x: i32; }\nexport fn make() -> Hidden { Hidden { x: 1 } }\n"),),
         name="app.sal"),
    Case("E_MODULE_UNSUPPORTED-bare-stdin", "디렉터리 없는 --stdin 이름으로는 로컬 모듈을 읽지 않는다",
         "spec/diagnostics.md:53", "module app;\nimport lib.util;\nfn main() {}\n",
         (1, "", "bare.sal:2:8: [E_MODULE_UNSUPPORTED] a source read from standard input under a name without a "
                 "directory has no module directory, so local module `lib.util` cannot be loaded; name the buffer by "
                 "its saved path (`--stdin DIR/FILE.sal`) or check the file\n"),
         ("check --stdin bare.sal",), files=(UTIL_SHOWN,), name="app.sal",
         stdin=b"module app;\nimport lib.util;\nfn main() {}\n", path_arg=False),
    Case("OK-module-limit-1024-files", "시작 소스와 모듈 1023개(파일 1024개)는 한도 안이라 빌드까지 출력 없이 성공한다",
         "compiler/prototype/modules.hpp:22 (max_files = 1024)", FAN_1023[0], (0, "", ""),
         files=FAN_1023[1], name="app.sal"),
    Case("E_MODULE_UNSUPPORTED-1025-files", "1025번째 파일을 여는 import(1025행)에서 한도를 보고한다",
         "compiler/prototype/modules.cpp:124", FAN_1024[0],
         (1, "", "$SRC:1025:8: [E_MODULE_UNSUPPORTED] a program can link at most 1024 source files\n"),
         files=FAN_1024[1], name="app.sal"),
    Case("E_NAME-module-missing-function", "직접 가져온 모듈에 없는 함수",
         "spec/diagnostics.md:55 (직접 가져온 모듈에 없는 함수를 부르면 E_NAME)",
         "module app;\nimport lib.util;\nfn main() { util::absent(); }\n",
         (1, "", "$SRC:3:13: [E_NAME] module `lib.util` has no function `absent`\n"), files=(UTIL_SHOWN,), name="app.sal"),
    Case("E_NAME-unqualified-exported", "한정자 없이 부른 이름을 가져온 모듈이 공개하면 한정자 붙인 호출을 알려 준다",
         "spec/diagnostics.md:55", "module app;\nimport lib.util;\nfn main() { shown(); }\n",
         (1, "", "$SRC:3:13: [E_NAME] unknown function `shown`; define it with `fn shown(...)` or check the spelling; "
                 "an imported module exports it as `util::shown`\n"), files=(UTIL_SHOWN,), name="app.sal"),
    Case("E_TYPE-inside-module", "가져온 모듈 안의 타입 오류는 그 파일의 행·열을 가리킨다",
         "spec/diagnostics.md:44 (원인이 있는 파일의 행·열)", "module app;\nimport lib.util;\nfn main() { util::shown(); }\n",
         (1, "", "$DIR/lib/util.sal:2:34: [E_TYPE] let x expects i32 but receives bool\n"),
         files=(("lib/util.sal", "module lib.util;\nexport fn shown() { let x: i32 = true; }\n"),), name="app.sal"),
    Case("E_RUNTIME-inside-module", "가져온 모듈의 실행 오류는 세 엔진에서 그 모듈의 경로로 보고한다",
         "spec/diagnostics.md:55 (가져온 모듈의 실행 오류도 AST·MIR·네이티브에서 그 모듈의 경로로 보고한다)",
         "module app;\nimport lib.util;\nfn main() { io::println(util::half(0)); }\n",
         (1, "", "$DIR/lib/util.sal:4:7: [E_RUNTIME] i32 division by zero\n"), RUNTIME,
         files=(("lib/util.sal", "module lib.util;\nexport fn half(n: i32) -> i32 {\n    let z: i32 = 0;\n    n / z\n}\n"),),
         name="app.sal"),
)

# ----- .salproj (E_PROJECT · E_PROJECT_IO) -----------------------------------------------------------
# 선언 파일은 $DIR/app.salproj이고 $SRC가 그 경로다. 시작 소스가 필요하면 app.sal을 함께 둔다.

APP_OK = ("app.sal", 'module app;\nfn main() { io::println("ok"); }\n')

PROJECT_CASES = (
    Case("E_PROJECT-unknown-key", "오타 키는 모든 명령에서 선언 위치를 가리킨다(종료 코드 1)",
         "spec/diagnostics.md:38, :40 (선언의 문법 오류는 1)", 'entry "app.sal";\nentyr "x.sal";\n',
         (1, "", "$SRC:2:1: [E_PROJECT] unknown manifest key 'entyr'; expected 'entry', 'checks', 'requirements', "
                 "'runtime_backend', 'kcenon_adapters', 'report', 'report_format', or 'data'\n"),
         ("project --check", "project", "check", "run", "run --engine mir", "build", "verify"),
         files=(APP_OK,), name="app.salproj"),
    Case("E_PROJECT-not-a-key", "키 자리의 문자열 리터럴",
         "compiler/prototype/parse.cpp:2748", '"app.sal";\n',
         (1, "", "$SRC:1:1: [E_PROJECT] expected a manifest key ('entry', 'checks', 'requirements', 'runtime_backend', "
                 "'kcenon_adapters', 'report', 'report_format', or 'data'), found a string literal\n"),
         PROJECT, name="app.salproj"),
    Case("E_PROJECT-duplicate-key", "같은 지시어를 두 번 쓰면 두 번째를 가리킨다",
         "spec/diagnostics.md:38 (같은 지시어를 두 번 쓰면)", 'entry "app.sal";\nentry "app.sal";\n',
         (1, "", "$SRC:2:1: [E_PROJECT] duplicate manifest key 'entry'; each key may appear only once\n"), PROJECT,
         files=(APP_OK,), name="app.salproj"),
    Case("E_PROJECT-unquoted-path", "경로는 큰따옴표 문자열이다",
         "compiler/prototype/project.hpp:4", "entry app.sal;\n",
         (1, "", "$SRC:1:7: [E_PROJECT] expected a double-quoted path after 'entry', found identifier 'app'\n"),
         PROJECT, name="app.salproj"),
    Case("E_PROJECT-empty-path", "빈 경로",
         "compiler/prototype/parse.cpp:2756", 'entry "";\n',
         (1, "", "$SRC:1:7: [E_PROJECT] the 'entry' path is empty\n"), PROJECT, name="app.salproj"),
    Case("E_PROJECT-nul-in-path", "NUL을 담은 경로(\\0 이스케이프)",
         "compiler/prototype/parse.cpp:2758", 'entry "a\\0.sal";\n',
         (1, "", "$SRC:1:7: [E_PROJECT] the 'entry' path contains a NUL character\n"), PROJECT, name="app.salproj"),
    Case("E_PROJECT-entry-extension", "entry는 .sal 파일이어야 한다",
         "compiler/prototype/parse.cpp:2761", 'entry "app.txt";\n',
         (1, "", "$SRC:1:7: [E_PROJECT] the 'entry' path must name a '.sal' source file\n"), PROJECT, name="app.salproj"),
    Case("E_PROJECT-missing-semicolon", "경로 뒤 ';' 누락은 다음 토큰을 가리킨다",
         "compiler/prototype/parse.cpp:2766", 'entry "app.sal"\nchecks "."\n',
         (1, "", "$SRC:2:1: [E_PROJECT] expected ';' after the 'entry' path, found identifier 'checks'\n"), PROJECT,
         files=(APP_OK,), name="app.salproj"),
    Case("E_PROJECT-missing-entry", "entry가 없으면 입력 끝을 가리키며 예시를 보여 준다",
         "compiler/prototype/project.hpp:14 (entry는 필수다)", '// only checks\nchecks "tests";\n',
         (1, "", "$SRC:3:1: [E_PROJECT] missing required manifest key 'entry'; add entry \"main.sal\";\n"), PROJECT,
         name="app.salproj"),
    Case("E_SYNTAX-manifest-string", "선언 파일의 문자열 자체를 읽을 수 없으면 Salus 렉서의 E_SYNTAX가 나온다",
         "spec/diagnostics.md:38 (문자열이나 주석 자체를 읽을 수 없으면 E_SYNTAX)", 'entry "app.sal;\n',
         (1, "", "$SRC:1:7: [E_SYNTAX] unterminated string literal; add a closing '\"'\n"), PROJECT, name="app.salproj"),
    Case("OK-manifest-trivia", "선언 파일도 소스 렉서처럼 BOM·블록 주석·줄 주석을 건너뛴다. 세 엔진이 entry를 실행한다",
         "compiler/prototype/parse.cpp:2734 (주석·BOM 처리가 같다)", '﻿/* c */ entry "app.sal"; // x\n',
         (0, "ok\n", ""), RUNTIME, files=(APP_OK,), name="app.salproj"),
    Case("E_PROJECT_IO-missing-manifest", "읽을 수 없는 선언 파일은 E_PROJECT_IO와 종료 코드 2다(위치는 1:1)",
         "spec/diagnostics.md:40 (run이나 verify가 선언 파일을 읽을 수 없으면 E_PROJECT_IO와 종료 코드 2)", None,
         (2, "", "$SRC:1:1: [E_PROJECT_IO] cannot read the project manifest\n"),
         ("check", "run", "run --engine mir", "build", "verify", "project"), name="app.salproj"),
    Case("E_PROJECT_IO-directory-manifest", "선언 파일 이름의 디렉터리도 읽을 수 없는 선언 파일이다",
         "spec/diagnostics.md:40", None, (2, "", "$SRC:1:1: [E_PROJECT_IO] cannot read the project manifest\n"),
         ("check", "run"), files=(("app.salproj/keep.txt", ""),), name="app.salproj"),
)

# ----- E_RUNTIME: 세 엔진 --------------------------------------------------------------------------

RUNTIME_CASES = (
    Case("E_RUNTIME-i32-division-by-zero", "i32 0 나눗셈은 '/' 위치에서 보고한다",
         "spec/diagnostics.md:20; compiler/prototype/i32.cpp:58",
         in_main("let a: i32 = 7; let b: i32 = 0; io::println(a / b);"),
         (1, "", "$SRC:3:47: [E_RUNTIME] i32 division by zero\n"), RUNTIME),
    Case("E_RUNTIME-i32-add", "i32 덧셈 넘침", "spec/diagnostics.md:20; compiler/prototype/i32.cpp:66",
         in_main("let a: i32 = 2147483647; io::println(a + 1);"),
         (1, "", "$SRC:3:40: [E_RUNTIME] i32 overflow in `+`\n"), RUNTIME),
    Case("E_RUNTIME-i32-subtract", "i32 뺄셈 넘침", "spec/diagnostics.md:20",
         in_main("let a: i32 = -2147483648; io::println(a - 1);"),
         (1, "", "$SRC:3:41: [E_RUNTIME] i32 overflow in `-`\n"), RUNTIME),
    Case("E_RUNTIME-i32-multiply", "i32 곱셈 넘침", "spec/diagnostics.md:20",
         in_main("let a: i32 = 65536; io::println(a * a);"),
         (1, "", "$SRC:3:35: [E_RUNTIME] i32 overflow in `*`\n"), RUNTIME),
    Case("E_RUNTIME-i32-min-div", "i32 최솟값 / -1은 검사를 통과하고 실행 중 '/'에서 넘친다",
         "docs/usage.md#부호-있는-32비트-정수로-계산하기",
         in_main("let a: i32 = -2147483648; let b: i32 = -1; io::println(a / b);"),
         (1, "", "$SRC:3:58: [E_RUNTIME] i32 overflow in `/`\n"), RUNTIME),
    Case("E_RUNTIME-i32-remainder-by-zero", "i32 0 나머지는 '/'와 같은 진단을 '%' 위치에서 보고한다",
         "spec/diagnostics.md:24; compiler/prototype/i32.cpp",
         in_main("let a: i32 = 7; let b: i32 = 0; io::println(a % b);"),
         (1, "", "$SRC:3:47: [E_RUNTIME] i32 division by zero\n"), RUNTIME),
    Case("E_RUNTIME-i32-min-remainder", "i32 최솟값 % -1은 '/'와 같이 넘침으로 보고한다",
         "spec/diagnostics.md:24; compiler/prototype/i32.cpp",
         in_main("let a: i32 = -2147483648; let b: i32 = -1; io::println(a % b);"),
         (1, "", "$SRC:3:58: [E_RUNTIME] i32 overflow in `%`\n"), RUNTIME),
    Case("E_RUNTIME-i32-negate", "i32 최솟값의 단항 부정은 '-' 넘침이다",
         "spec/diagnostics.md:20", in_main("let a: i32 = -2147483648; io::println(-a);"),
         (1, "", "$SRC:3:39: [E_RUNTIME] i32 overflow in `-`\n"), RUNTIME),
    Case("E_RUNTIME-f64-division-by-zero", "f64 0 나눗셈", "compiler/prototype/engine.cpp:4073",
         in_main("let a = 1.0; let b = 0.0; io::println(a / b);"),
         (1, "", "$SRC:3:41: [E_RUNTIME] division by zero\n"), RUNTIME),
    # 0.0 / 0.0은 무한대가 아니라 NaN이 된다. 제수 0 검사를 무한대 결과에만 걸면 NaN의 유한성 진단으로 바뀌어 이 사례가 실패한다.
    Case("E_RUNTIME-f64-zero-over-zero", "f64 0.0 / 0.0도 NaN을 내지 않고 같은 0 나눗셈 진단으로 멈추며 뒤 문장을 실행하지 않는다",
         "docs/03-safety.md#33-c의-ub를-하나씩-없애기 (ANO-007의 결정); compiler/prototype/engine.cpp",
         in_main('io::println("before"); let a = 0.0; let b = 0.0; io::println(a / b); io::println("after");'),
         (1, "before\n", "$SRC:3:64: [E_RUNTIME] division by zero\n"), RUNTIME),
    Case("E_RUNTIME-f64-overflow", "유한하지 않은 f64 곱셈 결과", "compiler/prototype/engine.cpp:4077",
         in_main("let a = 1e300; io::println(a * a);"),
         (1, "", "$SRC:3:30: [E_RUNTIME] numeric overflow: the result of `*` is not a finite f64\n"), RUNTIME),
    Case("E_RUNTIME-f64-literal", "f64로 나타낼 수 없는 리터럴(1e400)은 정적 검사를 통과하고 평가할 때 보고한다",
         "compiler/prototype/engine.cpp:3658", in_main("io::println(1e400);"),
         (1, "", "$SRC:3:13: [E_RUNTIME] numeric overflow: the numeric literal is not a finite f64\n"), RUNTIME),
    Case("E_RUNTIME-unit-conversion", "단위 환산 결과가 유한하지 않다", "compiler/prototype/engine.cpp:3751",
         in_main("let a = 1e308[kg]; io::println(a as f64[mg]);"),
         (1, "", "$SRC:3:34: [E_RUNTIME] numeric overflow: the unit conversion result is not a finite f64\n"), RUNTIME),
    Case("E_RUNTIME-distance", "점 사이 거리가 유한하지 않다", "compiler/prototype/engine.cpp:3981",
         in_main("let p = Point3::<Lps>::new(1e308[mm], 1e308[mm], 0.0[mm]); "
                 "let q = Point3::<Lps>::new(-1e308[mm], -1e308[mm], 0.0[mm]); io::println(p.distance(q));"),
         (1, "", "$SRC:3:135: [E_RUNTIME] numeric overflow: the distance is not a finite f64\n"), RUNTIME),
    Case("E_RUNTIME-recursion-limit", "AST·MIR 인터프리터의 중첩 호출 256번 한도를 재귀 호출 위치에서 보고한다",
         "compiler/prototype/frontend/syntax.hpp:37", "module m;\nfn f(n: i32) -> i32 { f(n) + 1 }\nfn main() { io::println(f(0)); }\n",
         (1, "", "$SRC:2:23: [E_RUNTIME] recursion limit of 256 nested calls exceeded in `f`\n"),
         ("run", "run --engine mir")),
    Case("E_RUNTIME-native-stack-guard", "네이티브 바이너리는 256호출 상한 대신 스레드 스택 가드로 무한 재귀를 보고한다",
         "compiler/prototype/runtime/native_runtime.cpp", "module m;\nfn f(n: i32) -> i32 { f(n) + 1 }\nfn main() { io::println(f(0)); }\n",
         (1, "", "$SRC:2:23: [E_RUNTIME] stack overflow: call stack guard exceeded in `f`\n"),
         ("native",)),
    Case("E_RUNTIME-precondition", "거짓 사전조건은 pre 조건식 위치에서 보고한다",
         "spec/diagnostics.md:24", "module m;\nfn half(n: i32) -> i32 pre(n > 0) { n / 2 }\nfn main() { io::println(half(0)); }\n",
         (1, "", "$SRC:2:24: [E_RUNTIME] precondition failed in `half`\n"), RUNTIME),
    Case("E_RUNTIME-postcondition", "거짓 사후조건은 post 위치에서 보고한다",
         "spec/diagnostics.md:24; examples/contracts.sal:5",
         "module m;\nfn half(n: i32) -> i32 post(r: r > 0) { n / 2 }\nfn main() { io::println(half(1)); }\n",
         (1, "", "$SRC:2:24: [E_RUNTIME] postcondition failed in `half`\n"), RUNTIME),
    Case("E_RUNTIME-index-past-end", "배열 길이와 같은 첨자는 여는 대괄호를 가리킨다",
         "spec/diagnostics.md:26", in_main("let xs = [1, 2, 3]; let i: i32 = 3; io::println(xs[i]);"),
         (1, "", "$SRC:3:51: [E_RUNTIME] array index out of bounds\n"), RUNTIME),
    Case("E_RUNTIME-index-negative", "음수 첨자", "spec/diagnostics.md:26",
         "module m;\nfn main() {\n    let xs = [1, 2, 3];\n    let i: i32 = -1;\n    io::println(xs[i]);\n}\n",
         (1, "", "$SRC:5:19: [E_RUNTIME] array index out of bounds\n"), RUNTIME),
    Case("E_RUNTIME-vec-index-past-end", "Vec 길이와 같은 첨자는 여는 대괄호를 가리킨다",
         "spec/diagnostics.md:26",
         in_main("var xs = Vec::<i32>::new(); xs.push(1); let i: i32 = 1; io::println(xs[i]);"),
         (1, "", "$SRC:3:71: [E_RUNTIME] Vec index out of bounds\n"), RUNTIME),
    Case("E_RUNTIME-assert", "거짓 assert는 앞선 출력을 남기고 assert 위치에서 보고한다",
         "spec/diagnostics.md:24", in_main('io::println("before"); assert(1 > 2);'),
         (1, "before\n", "$SRC:3:24: [E_RUNTIME] assertion failed\n"), RUNTIME),
    Case("E_RUNTIME-read-line-utf8", "io::read_line이 잘못된 UTF-8을 읽으면 호출 위치에서 보고한다",
         "spec/diagnostics.md:34", in_main("let s = io::read_line(); io::println(s);"),
         (1, "", "$SRC:3:9: [E_RUNTIME] cannot read a UTF-8 input line\n"), RUNTIME, stdin=b"\xff\n"),
    Case("E_RUNTIME-channel-capacity", "용량 0 채널", "spec/diagnostics.md:28",
         "module m;\nasync fn main() {\n    let ch = channel::bounded(0);\n}\n",
         (1, "", "$SRC:3:14: [E_RUNTIME] channel capacity must be positive\n"), RUNTIME),
    Case("E_RUNTIME-sleep-negative", "음수 틱의 sleep_until은 앞선 출력 뒤에 호출 위치에서 보고한다",
         "spec/diagnostics.md:30", 'module m;\nasync fn main() {\n    io::println("wait");\n    time::sleep_until(-1).await;\n}\n',
         (1, "wait\n", "$SRC:4:5: [E_RUNTIME] timer tick must be nonnegative\n"), RUNTIME),
    Case("E_RUNTIME-timeout-negative", "음수 기한의 timeout_at", "spec/diagnostics.md:30",
         "module m;\nasync fn main() {\n    let done = task::timeout_at(-3, async |s| { }).await;\n}\n",
         (1, "", "$SRC:3:16: [E_RUNTIME] timer tick must be nonnegative\n"), RUNTIME),
    Case("E_RUNTIME-empty-join", "회수할 CPU 잡이 없는 join_next", "docs/usage.md:972 (빈 상태에서 회수하면 E_RUNTIME)",
         "module m;\nasync fn main() {\n    task::scope(async |s| { let v = s.join_next().await; }).await;\n}\n",
         (1, "", "$SRC:3:39: [E_RUNTIME] no CPU job to collect in this scope\n"), RUNTIME),
    Case("OK-cpu-job-limit-256", "스코프에 회수하지 않은 CPU 잡 256개까지는 제출할 수 있다(아래 사례와 경계를 이룬다)",
         "docs/usage.md:972 (스코프당 미회수 잡은 최대 256개)",
         "module m;\nfn k(n: i32) -> i32 { n }\nasync fn main() {\n    task::scope(async |s| {\n"
         "        for i in 0..256 { s.spawn_parallel(k(i)); }\n    }).await;\n}\n", (0, "", ""), RUNTIME),
    Case("E_RUNTIME-cpu-job-limit-257", "257번째 미회수 CPU 잡은 제출 위치에서 보고한다",
         "docs/usage.md:972 (상한을 넘겨 제출하면 해당 호출 위치에서 E_RUNTIME); compiler/prototype/scheduler.cpp:310",
         "module m;\nfn k(n: i32) -> i32 { n }\nasync fn main() {\n    task::scope(async |s| {\n"
         "        for i in 0..257 { s.spawn_parallel(k(i)); }\n    }).await;\n}\n",
         (1, "", "$SRC:5:29: [E_RUNTIME] CPU job limit of 256 uncollected results in this scope\n"), RUNTIME),
    Case("E_RUNTIME-deadlock-main", "깨울 태스크가 없는 수신은 교착 상태로 보고한다",
         "spec/diagnostics.md:28 (채널을 기다리는 태스크를 깨울 실행이 남지 않으면)",
         "module m;\nasync fn main() {\n    let ch = channel::bounded(1);\n    let v = ch.recv().await;\n}\n",
         (1, "", "$SRC:4:16: [E_RUNTIME] task deadlock: task 0 blocked on receive (1 task(s) blocked)\n"), RUNTIME),
    Case("E_RUNTIME-deadlock-child", "모두 막히면 채널 대기 중인 자식 태스크의 위치를 고른다",
         "spec/diagnostics.md:55 (교착 상태는 스케줄러가 고른 대기 연산의 위치); compiler/prototype/scheduler.cpp:696",
         "module m;\nasync fn wait(c: Channel<i32>) { let v = c.recv().await; }\nasync fn main() {\n"
         "    let ch = channel::bounded(1);\n    task::scope(async |s| { s.spawn(wait(ch)); }).await;\n}\n",
         (1, "", "$SRC:2:44: [E_RUNTIME] task deadlock: task 1 blocked on receive (2 task(s) blocked)\n"), RUNTIME),
    Case("E_RUNTIME-destructor-panic", "소멸자의 패닉은 본문 출력 뒤에 소멸자 위치에서 보고한다",
         "docs/usage.md#구조체의-소유권과-해제-순서-확인하기",
         'module m;\nstruct G { ~G() { assert(false); } }\nfn main() {\n    let g = G {};\n    io::println("body");\n}\n',
         (1, "body\n", "$SRC:2:19: [E_RUNTIME] assertion failed\n"), RUNTIME),
    Case("E_RUNTIME-double-panic", "언와인드 중 소멸자가 다시 패닉하면 이중 패닉으로 끝내고 두 번째 패닉 위치를 보고한다",
         "docs/03-safety.md:234 (이중 패닉); docs/usage.md:1362; compiler/prototype/engine.cpp:3170",
         "module m;\nstruct G { ~G() { assert(false); } }\nfn main() {\n    let g = G {};\n    let a: i32 = 0;\n"
         "    io::println(1 / a);\n}\n",
         (1, "", "$SRC:2:19: [E_RUNTIME] double panic while unwinding: assertion failed\n"), RUNTIME),
    Case("E_RUNTIME-i64-add", "i64 덧셈 넘침", "spec/diagnostics.md:20; compiler/prototype/i32.cpp",
         in_main("let a: i64 = 9223372036854775807; io::println(a + 1);"),
         (1, "", "$SRC:3:49: [E_RUNTIME] i64 overflow in `+`\n"), RUNTIME),
    Case("E_RUNTIME-i64-subtract", "i64 뺄셈 넘침", "spec/diagnostics.md:20; compiler/prototype/i32.cpp",
         in_main("let a: i64 = -9223372036854775808; io::println(a - 1);"),
         (1, "", "$SRC:3:50: [E_RUNTIME] i64 overflow in `-`\n"), RUNTIME),
    Case("E_RUNTIME-i64-multiply", "i64 곱셈 넘침", "spec/diagnostics.md:20; compiler/prototype/i32.cpp",
         in_main("let a: i64 = 4000000000; io::println(a * a);"),
         (1, "", "$SRC:3:40: [E_RUNTIME] i64 overflow in `*`\n"), RUNTIME),
    Case("E_RUNTIME-i64-division-by-zero", "i64 0 나눗셈", "spec/diagnostics.md:20; compiler/prototype/i32.cpp",
         in_main("let a: i64 = 7; let b: i64 = 0; io::println(a / b);"),
         (1, "", "$SRC:3:47: [E_RUNTIME] i64 division by zero\n"), RUNTIME),
    Case("E_RUNTIME-i64-min-div", "i64 최솟값 / -1 넘침", "spec/diagnostics.md:20; compiler/prototype/i32.cpp",
         in_main("let a: i64 = -9223372036854775808; let b: i64 = -1; io::println(a / b);"),
         (1, "", "$SRC:3:67: [E_RUNTIME] i64 overflow in `/`\n"), RUNTIME),
    Case("E_RUNTIME-i64-min-remainder", "i64 최솟값 % -1 넘침", "spec/diagnostics.md:24; compiler/prototype/i32.cpp",
         in_main("let a: i64 = -9223372036854775808; let b: i64 = -1; io::println(a % b);"),
         (1, "", "$SRC:3:67: [E_RUNTIME] i64 overflow in `%`\n"), RUNTIME),
    Case("E_RUNTIME-i64-negate", "i64 최솟값 단항 부정 넘침", "spec/diagnostics.md:20; compiler/prototype/i32.cpp",
         in_main("let a: i64 = -9223372036854775808; io::println(-a);"),
         (1, "", "$SRC:3:48: [E_RUNTIME] i64 overflow in `-`\n"), RUNTIME),
    Case("E_RUNTIME-u32-add", "u32 덧셈 넘침", "compiler/prototype/i32.cpp",
         in_main("let a: u32 = 4294967295; io::println(a + 1);"),
         (1, "", "$SRC:3:40: [E_RUNTIME] u32 overflow in `+`\n"), RUNTIME),
    Case("E_RUNTIME-u32-subtract", "u32 뺄셈 아래넘침", "compiler/prototype/i32.cpp",
         in_main("let a: u32 = 0; io::println(a - 1);"),
         (1, "", "$SRC:3:31: [E_RUNTIME] u32 overflow in `-`\n"), RUNTIME),
    Case("E_RUNTIME-u32-division-by-zero", "u32 0 나눗셈", "compiler/prototype/i32.cpp",
         in_main("let a: u32 = 7; let b: u32 = 0; io::println(a / b);"),
         (1, "", "$SRC:3:47: [E_RUNTIME] u32 division by zero\n"), RUNTIME),
    Case("E_RUNTIME-u64-add", "u64 덧셈 넘침", "compiler/prototype/i32.cpp",
         in_main("let a: u64 = 18446744073709551615; io::println(a + 1);"),
         (1, "", "$SRC:3:50: [E_RUNTIME] u64 overflow in `+`\n"), RUNTIME),
    Case("E_RUNTIME-u64-subtract", "u64 뺄셈 아래넘침", "compiler/prototype/i32.cpp",
         in_main("let a: u64 = 0; io::println(a - 1);"),
         (1, "", "$SRC:3:31: [E_RUNTIME] u64 overflow in `-`\n"), RUNTIME),
    Case("E_RUNTIME-u64-division-by-zero", "u64 0 나눗셈", "compiler/prototype/i32.cpp",
         in_main("let a: u64 = 7; let b: u64 = 0; io::println(a / b);"),
         (1, "", "$SRC:3:47: [E_RUNTIME] u64 division by zero\n"), RUNTIME),
    Case("E_RUNTIME-i32-shift-range", "i32 시프트 범위 [0, 31] 밖", "compiler/prototype/i32.cpp",
         in_main("let a: i32 = 1; let s: i32 = 32; io::println(a << s);"),
         (1, "", "$SRC:3:48: [E_RUNTIME] i32 shift count out of range [0, 31]\n"), RUNTIME),
    Case("E_RUNTIME-i64-shift-range", "i64 시프트 범위 [0, 63] 밖", "compiler/prototype/i32.cpp",
         in_main("let a: i64 = 1; let s: i64 = 64; io::println(a << s);"),
         (1, "", "$SRC:3:48: [E_RUNTIME] i64 shift count out of range [0, 63]\n"), RUNTIME),
    Case("E_RUNTIME-u32-shift-range", "u32 시프트 범위 [0, 31] 밖", "compiler/prototype/i32.cpp",
         in_main("let a: u32 = 1; let s: u32 = 32; io::println(a >> s);"),
         (1, "", "$SRC:3:48: [E_RUNTIME] u32 shift count out of range [0, 31]\n"), RUNTIME),
    Case("E_RUNTIME-u64-shift-range", "u64 시프트 범위 [0, 63] 밖", "compiler/prototype/i32.cpp",
         in_main("let a: u64 = 1; let s: u64 = 64; io::println(a >> s);"),
         (1, "", "$SRC:3:48: [E_RUNTIME] u64 shift count out of range [0, 63]\n"), RUNTIME),
    Case("E_RUNTIME-i32-unit-overflow", "i32 단위 환산 넘침", "compiler/prototype/i32.cpp",
         in_main("let a: i32[kg] = 2147483647[kg]; io::println(a as i32[mg]);"),
         (1, "", "$SRC:3:48: [E_RUNTIME] i32 unit conversion overflow\n"), RUNTIME),
    Case("E_RUNTIME-i64-unit-overflow", "i64 단위 환산 넘침", "compiler/prototype/i32.cpp",
         in_main("let a: i64[kg] = 9223372036854775807[kg]; io::println(a as i64[mg]);"),
         (1, "", "$SRC:3:57: [E_RUNTIME] i64 unit conversion overflow\n"), RUNTIME),
    Case("E_RUNTIME-f32-division-by-zero", "f32 0 나눗셈", "spec/diagnostics.md:20",
         in_main("let a: f32 = 1.0; let b: f32 = 0.0; io::println(a / b);"),
         (1, "", "$SRC:3:51: [E_RUNTIME] division by zero\n"), RUNTIME),
    Case("E_RUNTIME-f32-overflow", "유한하지 않은 f32 곱셈 결과", "spec/diagnostics.md:20",
         in_main("let a: f32 = 1e30; io::println(a * a);"),
         (1, "", "$SRC:3:34: [E_RUNTIME] numeric overflow: the result of `*` is not a finite f32\n"), RUNTIME),
    Case("E_RUNTIME-f32-literal", "f32로 나타낼 수 없는 리터럴(1e40)은 실행 시 보고한다", "spec/diagnostics.md:20",
         in_main("let a: f32 = 1e40; io::println(a);"),
         (1, "", "$SRC:3:14: [E_RUNTIME] numeric overflow: the numeric literal is not a finite f32\n"), RUNTIME),
    Case("E_RUNTIME-bounded-loop", "#[bounded(N)] 반복 횟수 초과", "compiler/prototype/mir_llvm.cpp:2648",
         in_main("var i: i32 = 0;\n    #[bounded(3)]\n    while i < 10 { i += 1; }"),
         (1, "", "$SRC:5:5: [E_RUNTIME] bounded loop exceeded iteration limit 3\n"), RUNTIME),
    Case("E_RUNTIME-duration-non-finite", "Duration::from_secs_f64 비유한 초 거부", "compiler/prototype/duration.hpp:12",
         in_main("io::println(Duration::from_secs_f64(f64::NAN, round: Nearest));"),
         (1, "", "$SRC:3:13: [E_RUNTIME] Duration conversion requires finite seconds\n"), RUNTIME),
    Case("E_RUNTIME-duration-overflow", "Duration::from_secs_f64 64비트 나노초 범위 초과", "compiler/prototype/duration.hpp:12",
         in_main("io::println(Duration::from_secs_f64(1e12, round: Nearest));"),
         (1, "", "$SRC:3:13: [E_RUNTIME] Duration conversion is outside the signed 64-bit nanosecond range\n"), RUNTIME),
    Case("E_RUNTIME-vec-remove-oob", "빈 Vec의 remove(0) 범위 밖 첨자", "spec/diagnostics.md:26",
         in_main("var v = Vec::<i32>::new(); io::println(v.remove(0));"),
         (1, "", "$SRC:3:42: [E_RUNTIME] Vec index out of bounds\n"), RUNTIME),
    Case("E_RUNTIME-supervise-negative-restarts", "task::supervise 음수 max_restarts", "docs/03-safety.md §3.10 (#18)",
         "module m;\nfn on_fail(a: i32) {}\nasync fn child() {}\n"
         "async fn main() { let _ = task::supervise(-1, 10, child(), on_fail).await; }\n",
         (1, "", "$SRC:4:27: [E_RUNTIME] supervisor max_restarts must be non-negative\n"), RUNTIME),
    Case("E_RUNTIME-supervise-negative-window", "task::supervise 음수 within_ticks", "docs/03-safety.md §3.10 (#18)",
         "module m;\nfn on_fail(a: i32) {}\nasync fn child() {}\n"
         "async fn main() { let _ = task::supervise(1, -1, child(), on_fail).await; }\n",
         (1, "", "$SRC:4:27: [E_RUNTIME] supervisor within_ticks must be non-negative\n"), RUNTIME),
    Case("E_AST-raw-ptr-frozen", "동결된 AST 인터프리터는 출력 전에 원시 포인터 타입을 E_AST로 거부하고 MIR/네이티브 엔진을 안내한다",
         "docs/adr/adr-017-execution-engine-consolidation.md (#611); compiler/prototype/typeck/engine_interpreter.cpp",
         'module m;\nfn main() {\n    io::println("before");\n    let p: Option<*const u8> = None;\n'
         '    io::println(p.is_none());\n}\n',
         (1, "", "$SRC:4:5: [E_AST] the frozen AST interpreter does not support raw pointer types "
                 "(`*const T` / `*mut T`); run with `--engine mir` (default `salus run`) or `salus build`\n"),
         ("run --engine ast",)),
    Case("E_AST-box-frozen", "동결된 AST 인터프리터는 출력 전에 Box<T>를 E_AST로 거부한다",
         "docs/adr/adr-017-execution-engine-consolidation.md (#611, #591); compiler/prototype/typeck/engine_interpreter.cpp",
         'module m;\nfn main() {\n    io::println("before");\n    let b = Box::new(1);\n'
         '    io::println(*b);\n}\n',
         (1, "", "$SRC:4:5: [E_AST] the frozen AST interpreter does not support heap indirection (`Box<T>`); "
                 "run with `--engine mir` (default `salus run`) or `salus build`\n"),
         ("run --engine ast",)),
    Case("E_AST-nested-vec-frozen", "동결된 AST 인터프리터는 출력 전에 중첩 Vec<T>를 E_AST로 거부한다",
         "docs/adr/adr-017-execution-engine-consolidation.md (#611, #591); compiler/prototype/typeck/engine_interpreter.cpp",
         'module m;\nfn main() {\n    io::println("before");\n    let vv = Vec::<Vec<i32>>::new();\n'
         '    io::println(vv.len());\n}\n',
         (1, "", "$SRC:4:5: [E_AST] the frozen AST interpreter does not support nested `Vec<T>` compositions; "
                 "run with `--engine mir` (default `salus run`) or `salus build`\n"),
         ("run --engine ast",)),
    Case("OK-ast-freeze-mir-native", "위 E_AST 사례의 동일 소스는 기본 MIR과 네이티브 엔진에서 정상 실행된다",
         "docs/adr/adr-017-execution-engine-consolidation.md (#611)",
         'module m;\nfn main() {\n    io::println("before");\n    let p: Option<*const u8> = None;\n'
         '    io::println(p.is_none());\n}\n',
         (0, "before\ntrue\n", ""), RUNTIME),
)

# ----- check --max-errors ---------------------------------------------------------------------------

THREE_SYNTAX = ("module m;\nfn a() { let x = ; }\nfn b() { let y = 1 +; }\nfn c() { let z: i32 = true; }\n"
                "fn main() { let w = ); }\n")  # 구문 오류 셋(2·3·5행)과 타입 오류 하나(4행)
THREE_SYNTAX_FIRST2 = ("$SRC:2:18: [E_SYNTAX] expected an expression, found ';'\n"
                       "$SRC:3:21: [E_SYNTAX] expected an expression, found ';'\n")
TYPE_ERRORS = ("module m;\nfn main() { a(); b(); }\nfn b() { let y: bool = 1; let z: i32 = true; }\n"
               "fn a() { let x: i32 = true; }\n")  # b에 두 개, a에 한 개

MAX_ERRORS_CASES = (
    Case("E_SYNTAX-max-errors-default", "기본값은 첫 진단 하나다. check, run, MIR, build 모두 같다",
         "docs/usage.md#여러-진단을-한-번에-확인하기 (기본 check는 첫 오류에서 끝난다)", THREE_SYNTAX,
         (1, "", "$SRC:2:18: [E_SYNTAX] expected an expression, found ';'\n")),
    Case("E_SYNTAX-max-errors-2", "N=2면 소스 순서로 앞의 두 개에서 멈춘다",
         "spec/diagnostics.md (E_SYNTAX: check --max-errors N)", THREE_SYNTAX, (1, "", THREE_SYNTAX_FIRST2),
         ("check --max-errors 2",)),
    Case("E_SYNTAX-max-errors-50", "N이 진단 수보다 크면 재개 가능한 구문 진단 셋만 나오고 4행의 타입 오류는 보고하지 않는다",
         "docs/usage.md#여러-진단을-한-번에-확인하기 (문법 오류를 먼저 고치면 다음 검사에서 함수별 정적 오류)", THREE_SYNTAX,
         (1, "", THREE_SYNTAX_FIRST2 + "$SRC:5:21: [E_SYNTAX] expected an expression, found ')'\n"),
         ("check --max-errors 50",)),
    Case("E_SYNTAX-max-errors-unterminated", "닫히지 않은 문자열 뒤로는 토큰 경계를 정할 수 없어 그 지점까지만 보고한다",
         "docs/usage.md#여러-진단을-한-번에-확인하기 (끝나지 않은 문자열·주석)",
         'module m;\nfn a() { let x = ; }\nfn b() { io::println("open); }\nfn main() { let w = ); }\n',
         (1, "", "$SRC:2:18: [E_SYNTAX] expected an expression, found ';'\n"
                 "$SRC:3:22: [E_SYNTAX] unterminated string literal; add a closing '\"'\n"), ("check --max-errors 5",)),
    Case("E_SYNTAX-max-errors-lexer-recovery", "잘못된 문자·수·이스케이프 뒤에서는 어휘소를 건너뛰고 다음 선언을 계속 검사한다",
         "compiler/prototype/parse.cpp:264 (resume)",
         'module m;\nfn a() { let x = 1 @ 2; }\nfn b() { let y = 12abc; }\nfn main() { let s = "\\q"; }\n',
         (1, "", "$SRC:2:20: [E_SYNTAX] unexpected character '@'; it is not part of the supported Salus syntax\n"
                 "$SRC:3:20: [E_SYNTAX] malformed numeric literal: unexpected character after the number (numeric "
                 "suffixes and exponent separators are not supported; attach units as 5.0[mg])\n"
                 r"$SRC:4:22: [E_SYNTAX] unknown escape sequence; supported escapes are \n \t \r \0 \\ \" \' and "
                 r"\u{XXXX}" + "\n"), ("check --max-errors 5",)),
    Case("E_NAME-max-errors-generic-called-once", "부른 제네릭 메서드 본문의 오류는 특수화 검사에서 한 번만 나온다. "
         "정의 지점 검사가 같은 진단을 다시 내지 않으며, 한도가 남아 있어 뒤 함수의 진단도 나온다",
         "compiler/prototype/engine.cpp (unspecialized_generic_method)",
         "module m;\nstruct Probe { fn echo<T>(&self, v: T) -> T { let x = undeclared_name; v } }\n"
         "fn main() { let probe = Probe {}; let y = probe.echo::<i32>(7); }\nfn other() { let z: bool = 3; }\n",
         (1, "", "$SRC:2:55: [E_NAME] unknown name `undeclared_name`; declare it with `let` or as a parameter before use\n"
                 "$SRC:4:28: [E_TYPE] let z expects bool but receives i32\n"), ("check --max-errors 5",)),
    Case("E_TYPE-max-errors-generic-nested-once", "부르지 않은 제네릭 메서드(call)가 다른 제네릭 메서드(inner)를 부르면 "
         "inner 본문의 오류는 inner의 정의 지점 진단으로 한 번만 나온다. 정의 지점 진단은 다른 본문의 진단 뒤에 나온다",
         "compiler/prototype/engine.cpp (definition_taint의 type_argument)",
         "module m;\nstruct Probe {\n    fn call<T>(&self, v: T) -> T { self.inner::<T>(v) }\n"
         "    fn inner<T>(&self, v: T) -> T { let x = undeclared_name; v }\n}\n"
         "fn main() { let probe = Probe {}; }\nfn other() { let z: bool = 3; }\n",
         (1, "", "$SRC:7:28: [E_TYPE] let z expects bool but receives i32\n"
                 "$SRC:4:45: [E_NAME] unknown name `undeclared_name`; declare it with `let` or as a parameter before use\n"),
         ("check --max-errors 5",)),
    Case("E_NAME-max-errors-generic-after-probe", "시험 타입 하나만 닿는 문장을 통과하면 그 시험 타입에서 뒤 문장의 "
         "`T`와 무관한 오류를 보고한다. a는 i32, b는 bool, c는 String에서만 둘째 문장에 이른다",
         "docs/02-syntax.md#27-컨셉과-제네릭; compiler/prototype/engine.cpp (check_generic_definition)",
         "module m;\nstruct Probe {\n"
         "    fn a<T>(&self, v: T) -> T { let n: i32 = v; let x = missing_a; v }\n"
         "    fn b<T>(&self, v: T) -> T { let n: bool = v; let x = missing_b; v }\n"
         "    fn c<T>(&self, v: T) -> T { let n: String = v; let x = missing_c; n }\n}\n"
         "fn main() { let p = Probe {}; }\n",
         (1, "", "$SRC:3:57: [E_NAME] unknown name `missing_a`" + "; declare it with `let` or as a parameter before use\n"
                 "$SRC:4:58: [E_NAME] unknown name `missing_b`" + "; declare it with `let` or as a parameter before use\n"
                 "$SRC:5:60: [E_NAME] unknown name `missing_c`" + "; declare it with `let` or as a parameter before use\n"),
         ("check --max-errors 5",)),
    Case("E_NAME-max-errors-generic-foreign-once", "부르지 않은 제네릭 메서드(use_box)의 닿지 않는 문장이 다른 제네릭 "
         "메서드(Box<i32>의 get)를 특수화하다 실패해도 그 오류는 get의 몫이다. get의 정의 지점 진단으로 한 번만 나온다",
         "compiler/prototype/engine.cpp (probe_foreign_failure_)",
         "module m;\nstruct Box<T> { value: T; fn get(&self) -> T { let q = missing; self.value } }\n"
         "struct Probe { fn use_box<T>(&self, v: T) -> T { let b = Box::<i32> { value: 1 }; let n = b.get(); v } }\n"
         "fn main() {}\n",
         (1, "", "$SRC:2:56: [E_NAME] unknown name `missing`" + "; declare it with `let` or as a parameter before use\n"),
         ("check --max-errors 5",)),
    Case("E_NAME-max-errors-generic-lazy-helper-once", "시험 특수화가 결과 타입을 추론하는 최상위 함수를 부르면 그 함수의 "
         "본문 오류는 그 함수의 검사에서 한 번만 나온다(교차검증 F1(a))",
         "compiler/prototype/engine.cpp (top_level_origin)",
         "module m;\nfn helper() -> Result<_> { let q = missing; Ok(1) }\n"
         "struct Probe { fn use_it<T>(&self, v: T) -> T { let _ = helper(); v } }\nfn main() { let p = Probe {}; }\n",
         (1, "", "$SRC:2:36: [E_NAME] unknown name `missing`" + "; declare it with `let` or as a parameter before use\n"), ("check --max-errors 5",)),
    Case("E_TYPE-max-errors-per-function", "타입 진단은 함수마다 첫 오류 하나이며 선언 순서(b, a)로 나온다",
         "docs/usage.md#여러-진단을-한-번에-확인하기 (함수별 정적 오류)", TYPE_ERRORS,
         (1, "", "$SRC:3:24: [E_TYPE] let y expects bool but receives i32\n"
                 "$SRC:4:23: [E_TYPE] let x expects i32 but receives bool\n"), ("check --max-errors 5",)),
    Case("E_TYPE-max-errors-truncates", "함수별 진단도 N개에서 자른다. 세 번째(E_NAME)는 나오지 않는다",
         "docs/usage.md#여러-진단을-한-번에-확인하기",
         "module m;\nfn a() { let x: i32 = true; }\nfn b() { let y: bool = 1; }\nfn main() { undefined(); }\n",
         (1, "", "$SRC:2:23: [E_TYPE] let x expects i32 but receives bool\n"
                 "$SRC:3:24: [E_TYPE] let y expects bool but receives i32\n"), ("check --max-errors 2",)),
    Case("E_NAME-max-errors-mixed-codes", "코드가 다른 함수별 진단(E_NAME, E_TYPE)도 소스 순서로 이어지고, N=3이 진단 수(2)보다 "
         "커도 그 두 개로 끝난다",
         "docs/usage.md#여러-진단을-한-번에-확인하기",
         "module m;\nfn main() { undefined(); }\nfn b() { let y: bool = 1; }\n",
         (1, "", "$SRC:2:13: [E_NAME] unknown function `undefined`; define it with `fn undefined(...)` or check the "
                 "spelling\n$SRC:3:24: [E_TYPE] let y expects bool but receives i32\n"), ("check --max-errors 3",)),
)

# ----- E_MIR: MIR 낮춤이 받아야 하는 구성(세 엔진 동등 실행) -------------------------------------------------
# MIR_SWITCHES의 네 열거형 값마다 그 값을 담은 프로그램을 세 엔진(AST·MIR·네이티브)에서 실행해 E_MIR 없이 정해진 출력이
# 나오는지 고정한다. mir는 (switch 대상, "열거값 …")이며 열거값마다 맡은 행이 정확히 하나다(test_mir_cases_cover_each_value_once).
# 한 행이 여러 값을 맡는 것은 같은 프로그램을 되풀이하지 않기 위해서다. 각 행의 값이 실제로 해당 switch에 닿는다는 것은
# 작성할 때 switch 머리에 도달 기록을 넣은 저장소 밖 사본으로 확인했다(예외: Construct·Tuple은 e.kind switch
# 앞의 구조체 분기가, Method::Spawn·SpawnJob은 메서드 switch 앞의 전용 분기가 맡아 각
# switch에 닿지 않고, Method::None은 수신자에서 흐름이 끝나 switch에 닿지 않는다. Cell 생성·읽기·쓰기는 스칼라 슬롯용
# 전용 경로에서 낮춘다. Option·Result·Vec의 조합 메서드도 switch 전에 각각의 전용 경로에서 낮춘다.
# 클로저 식과 Closure 타입은 지역 let에서 처리한다).
# 이 표는 그 도달 여부를 다시 확인하지 않는다.
MIR_BASIS = "compiler/prototype/mir_lower.cpp (unsupported → E_MIR, type.kind·e.kind·meta.method·meta.builtin 분기)"

MIR_CASES = (
    Case("OK-mir-local-numeric-inference", "함수 내 비제약 정수와 실수 추론 변수가 각각 i32·f64로 구체화되어 세 엔진에서 실행된다", MIR_BASIS,
         in_main("let x = 1; let y = 2.5; io::println(x + 2); io::println(y);"),
         (0, "3\n2.5\n", ""), RUNTIME, mir=(("type.kind", "IntVar FloatVar"),)),
    Case("OK-mir-float-bounds", "명시 NaN, min/max와 is_nan/is_finite를 세 엔진이 실행한다", MIR_BASIS,
         in_main("assert(f64::NAN.min(4.0).is_nan()); assert(4.0[mg].is_finite()); io::println(2.0.max(4.0));"),
         (0, "4\n", ""), RUNTIME, mir=(("meta.method", "FloatMin FloatMax FloatIsNan FloatIsFinite"),)),
    Case("OK-mir-return-expression", "match의 반환 식은 가장 안쪽 함수를 끝낸다", MIR_BASIS,
         "module m;\nfn pick(flag: bool) -> i32 { match flag { true => return 7, false => 9 } }\n"
         "fn main() { io::println(pick(true)); io::println(pick(false)); }\n",
         (0, "7\n9\n", ""), RUNTIME, mir=(("e.kind", "Return"),)),
    Case("OK-mir-async-move", "소유 퓨처의 생성과 저장, await에서 본문 실행", MIR_BASIS,
         "module m;\nasync fn main() { let value: i32 = 7; let pending = async move { value }; io::println(pending.await); }\n",
         (0, "7\n", ""), RUNTIME, mir=(("e.kind", "AsyncMove"),)),
    Case("OK-mir-scalars-and-branches", "스칼라 타입, 리터럴·이름·보간·사용자 함수 호출·단항·이항·변환·조건식·복합 대입, "
         "io::println을 세 엔진이 실행한다", f"{MIR_BASIS}; docs/usage.md#부호-있는-32비트-정수로-계산하기",
         "module m;\nfn twice(n: i32) -> i32 { n * 2 }\nfn main() {\n    var total: i32 = 0;\n    total += twice(3);\n"
         "    let ratio = 1.5 * 2.0;\n    let flag = !(total > 5);\n    let label = \"n\";\n"
         "    if flag { io::println(\"small\"); } else { io::println(f\"{label}={total}\"); }\n"
         "    io::println(total as f64 / ratio);\n    io::println(Some(true) ?? false);\n    ()\n}\n",
         (0, "n=6\n2\ntrue\n", ""), RUNTIME,
         mir=(("type.kind", "Void Number Int32 Bool Text"),
              ("e.kind", "Number String Unit Name Format Call Unary Binary Cast Boolean If Assign Coalesce"),
              ("meta.builtin", "None Println"))),
    Case("OK-mir-loops", "while·while let·for, break·continue, 범위 식과 Range 타입을 세 엔진이 실행한다",
         f"{MIR_BASIS}; examples/loops.sal",
         "module m;\nenum Next { More(i32), Done }\nfn step(n: i32) -> Next { if n < 2 { Next::More(n) } else { Next::Done } }\n"
         "fn main() {\n    var n: i32 = 0;\n"
         "    while n < 10 { n += 1; if n == 2 { continue; } if n == 4 { break; } io::println(n); }\n"
         "    for i in 0..2 { io::println(i); }\n    var k: i32 = 0;\n"
         "    while let Next::More(v) = step(k) { io::println(v + 10); k += 1; }\n}\n",
         (0, "1\n3\n0\n1\n10\n11\n", ""), RUNTIME,
         mir=(("type.kind", "Range"), ("e.kind", "While WhileLet For Break Continue Range"))),
    Case("OK-mir-loop-value", "값 있는 break로 끝나는 loop, i32 `%`, Vec 첨자 읽기를 세 엔진이 실행한다", MIR_BASIS,
         "module m;\nfn main() {\n    var xs = Vec::<i32>::new();\n    xs.push(9); xs.push(12);\n    var i: i32 = 0;\n"
         "    let found = loop { if xs[i] % 4 == 0 { break i; } i += 1; };\n    io::println(found);\n}\n",
         (0, "1\n", ""), RUNTIME, mir=(("e.kind", "Loop"),)),
    Case("OK-mir-structs-and-patterns", "구조체·열거형·튜플 생성(식 switch 앞의 구조체 분기), 필드 읽기, .clone(), 가드 있는 match와 "
         "if let을 세 엔진이 실행한다", f"{MIR_BASIS}, :752 (구조체·변형 생성); examples/enum.sal",
         "module m;\nstruct Dose { mg: i32; label: str; }\nenum Kind { Bolus(i32), Drip }\nfn main() {\n"
         "    let d = Dose { mg: 5, label: \"a\" };\n    let copy = d.label.clone();\n    io::println(f\"{d.mg} {copy}\");\n"
         "    let k = Kind::Bolus(d.mg);\n"
         "    let text = match k { Kind::Bolus(n) if n > 3 => \"big\", Kind::Bolus(n) => \"small\", Kind::Drip => \"drip\" };\n"
         "    io::println(text);\n    if let Kind::Drip = Kind::Drip { io::println(\"drip\"); }\n"
         "    let maybe: Dose? = Some(Dose { mg: 5, label: \"a\" });\n"
         "    if let Some(5) = maybe?.mg {}\n    let (number, _) = (7, true); io::println(number);\n}\n",
         (0, "5 a\nbig\ndrip\n7\n", ""), RUNTIME,
         mir=(("type.kind", "Struct"), ("e.kind", "Match IfLet Construct Field OptionalChain ChainValue Tuple"),
              ("meta.method", "Clone"))),
    Case("OK-mir-arrays", "배열 리터럴·반복 배열·첨자와 .len() 메서드 식을 세 엔진이 실행한다",
         f"{MIR_BASIS}; docs/usage.md#고정-길이-배열에서-원소-읽기",
         "module m;\nfn main() {\n    let a = [3, 4, 5];\n    let z = [0.5; 2];\n    io::println(a[2]);\n"
         "    io::println(a.len());\n    io::println(z[1]);\n}\n",
         (0, "5\n3\n0.5\n", ""), RUNTIME,
         mir=(("type.kind", "Array"), ("e.kind", "Array Repeat Index Method"), ("meta.method", "Len"))),
    Case("OK-mir-vector", "Vec의 빈 생성과 원소 추가·길이 읽기·복제·삭제·보존을 세 엔진이 실행한다", MIR_BASIS,
         "module m;\nfn main() { var values = Vec::<i32>::new(); values.push(7); io::println(values.len()); "
         "let copy = values.clone(); io::println(copy.len()); "
         "values.retain(|value| value > 0); io::println(values.remove(0)); }\n",
         (0, "1\n1\n7\n", ""), RUNTIME,
         mir=(("meta.builtin", "VecNew"), ("meta.method", "VecPush VecLen VecClone VecRemove VecRetain"))),
    Case("OK-mir-option-methods", "Some의 복제·변환과 연결, None의 기본값 선택을 확인한다", MIR_BASIS,
         "module m;\nfn half(x: i32) -> i32? { Some(x / 2) }\n"
         "fn main() { let a: i32? = Some(6); let b: i32? = None; "
         "io::println(a.is_some()); io::println(b.is_none()); "
         "io::println(a.clone().unwrap_or(-1)); "
         "io::println(a.map(|x| x + 4).and_then(|x| half(x)).unwrap_or(-1)); "
         "io::println(b.unwrap_or(17)); }\n",
         (0, "true\ntrue\n6\n5\n17\n", ""), RUNTIME,
         mir=(("meta.method", "OptionClone OptionMap OptionIsSome OptionIsNone OptionUnwrapOr OptionAndThen"),)),
    Case("OK-mir-result-methods", "성공값과 오류값을 구별하고 각각 변환한다", MIR_BASIS,
         "module m;\nstruct Fault { code: i32; }\n"
         "fn twice(x: i32) -> Result<i32, Fault> { Ok(x * 2) }\n"
         "fn main() { let a: Result<i32, Fault> = Ok(5); "
         "let b: Result<i32, Fault> = Err(Fault { code: 9 }); "
         "io::println(a.is_ok()); io::println(b.is_err()); "
         "io::println(a.map_or(0, |x| x + 2)); "
         "io::println(b.map_or(true, |x| x > 0)); "
         "io::println(a.map(|x| x + 1).and_then(|x| twice(x)).unwrap_or(-1)); "
         "match b.map_err(|e| Fault { code: e.code + 2 }) { "
         "Ok(_) => io::println(-1), Err(e) => io::println(e.code), } }\n",
         (0, "true\ntrue\n7\ntrue\n12\n11\n", ""), RUNTIME,
         mir=(("meta.method", "ResultMap ResultMapOr ResultIsOk ResultIsErr ResultUnwrapOr ResultAndThen ResultMapErr"),)),
    Case("OK-mir-vector-methods", "Vec의 변환·집계·조건 판정과 삭제 후 상태를 확인한다", MIR_BASIS,
         in_main("var v = Vec::<i32>::new(); v.push(2); v.push(3); v.push(4); "
                 "let w = v.filter(|x| x > 2).map(|x| x * 2); "
                 "io::println(w.fold(1, |acc, x| acc + x)); "
                 "io::println(w.any(|x| x == 6)); io::println(w.all(|x| x < 8)); "
                 "io::println(v.pop().unwrap_or(-1)); v.clear(); io::println(v.is_empty());"),
         (0, "15\ntrue\nfalse\n4\ntrue\n", ""), RUNTIME,
         mir=(("meta.method", "VecMap VecFilter VecIsEmpty VecPop VecClear VecFold VecAny VecAll"),)),
    Case("OK-mir-arc", "Arc 생성·복제와 공유 수신자 전달을 세 엔진이 실행한다", MIR_BASIS,
         "module m;\nstruct Held { fn code(&self) -> i32 { 7 } }\n"
         "fn main() { let first = Arc::new(Held {}); let second = first.clone(); io::println(second.code()); }\n",
         (0, "7\n", ""), RUNTIME, mir=(("meta.builtin", "ArcNew"), ("meta.method", "ArcClone"))),
    Case("OK-mir-f32", "binary32의 리터럴과 산술은 float 슬롯을 사용한다", MIR_BASIS,
         "module m;\nfn inc(x: f32) -> f32 { x + 1 }\nfn main() { io::println(inc(16777216)); }\n",
         (0, "16777216\n", ""), RUNTIME, mir=(("type.kind", "Float32"),)),
    Case("OK-mir-loinc-literal", "검사한 LOINC 리터럴의 코드를 보존한다", MIR_BASIS,
         'module m;\nfn main() { io::println(loinc!("12345-5")); }\n',
         (0, "12345-5\n", ""), RUNTIME, mir=(("type.kind", "LoincCode"), ("e.kind", "CodeLiteral"))),
    Case("OK-mir-snomed-literal", "검사한 SCTID의 18자리 코드를 보존한다", MIR_BASIS,
         'module m;\nfn main() { io::println(snomed!("999999990989121104")); }\n',
         (0, "999999990989121104\n", ""), RUNTIME, mir=(("type.kind", "SnomedCode"),)),
    Case("OK-mir-kcd-literals", "KCD 두 판의 코드를 원래 자릿수로 실행한다", MIR_BASIS,
         'module m;\nfn main() { io::println(kcd!("H26.00", edition: 8)); io::println(kcd!("H26.000", edition: 9)); }\n',
         (0, "H26.00\nH26.000\n", ""), RUNTIME, mir=(("type.kind", "Kcd8Code Kcd9Code"),)),
    Case("OK-mir-integer-range-type", "범위 타입의 검사 생성자와 Copy 스칼라 페이로드를 실행한다", MIR_BASIS,
         "module m;\ntype Window = u16 in 1..=7;\n"
         "fn main() { if let Ok(n) = Window::new(7) { io::println(n); } }\n",
         (0, "7\n", ""), RUNTIME, mir=(("type.kind", "RangeValue"), ("meta.builtin", "BoundedRangeNew"))),
    Case("OK-mir-integer-range-from-str", "정수 범위 타입의 외부 문자열 역직렬화와 ParseError 분기를 실행한다", MIR_BASIS,
         "module m;\ntype Window = u16 in 1..=7;\n"
         'fn main() { if let Ok(n) = Window::from_str("7") { io::println(n); } }\n',
         (0, "7\n", ""), RUNTIME, mir=(("meta.builtin", "BoundedRangeFromStr"),)),
    Case("OK-mir-duration", "명시적 초 변환은 반올림 후 i64[ns]를 반환한다", MIR_BASIS,
         "module m;\nfn main() { io::println(Duration::from_secs_f64(0.5, round: Nearest)); }\n",
         (0, "500000000 ns\n", ""), RUNTIME, mir=(("meta.builtin", "DurationFromSeconds"),)),
    Case("OK-mir-channel-task", "채널 생성·송수신, task::scope와 s.spawn(메서드 switch 앞의 Spawn 분기), .await를 세 엔진이 실행한다",
         f"{MIR_BASIS}, :835 (Spawn·SpawnJob 분기); docs/usage.md#채널의-수신-순서-확인하기",
         "module m;\nasync fn give(out: Channel<i32>) { out.send(7).await; }\nasync fn main() {\n"
         "    let ch = channel::bounded(1);\n    task::scope(async |s| {\n        s.spawn(give(ch));\n"
         "        io::println(ch.recv().await);\n    }).await;\n}\n",
         (0, "7\n", ""), RUNTIME,
         mir=(("type.kind", "Channel TaskScope"), ("e.kind", "Await Scope"),
              ("meta.method", "Spawn ChannelSend ChannelRecv"), ("meta.builtin", "ChannelBounded"))),
    Case("OK-mir-cpu-jobs", "우선순위 값(task::Priority)을 준 s.spawn_parallel과 join_next를 세 엔진이 실행하고 제출 순서로 회수한다",
         f"{MIR_BASIS}, :835; examples/cpu_jobs.sal",
         "module m;\nfn square(n: i32) -> i32 { n * n }\nasync fn main() {\n"
         "    let level: task::Priority = task::Priority::High;\n    task::scope(async |s| {\n"
         "        s.spawn_parallel(square(3), level);\n        s.spawn_parallel(square(4));\n"
         "        io::println(s.join_next().await);\n        io::println(s.join_next().await);\n    }).await;\n}\n",
         (0, "9\n16\n", ""), RUNTIME,
         mir=(("type.kind", "JobPriority"), ("meta.method", "SpawnJob NextJob"))),
    Case("OK-mir-atomic", "AtomicI32::new·load·store를 세 엔진이 실행한다", f"{MIR_BASIS}; docs/usage.md#원자적-읽기의-반환값-확인하기",
         "module m;\nfn main() {\n    let cell = AtomicI32::new(1);\n    cell.store(cell.load() + 4);\n"
         "    io::println(cell.load());\n}\n",
         (0, "5\n", ""), RUNTIME,
         mir=(("type.kind", "Atomic"), ("meta.method", "AtomicLoad AtomicStore"), ("meta.builtin", "AtomicNew"))),
    Case("OK-mir-owned-cell", "Cell<i32> 생성·정수 읽기·쓰기와 소유 이동을 세 엔진이 실행한다",
         f"{MIR_BASIS}, :891 (소유 셀); review/p1a-semantics/README.md",
         "module m;\nfn main() {\n    let cell: Cell<i32> = Cell::new(2);\n"
         "    let moved = cell;\n    moved.set(moved.get() + 3);\n    io::println(moved.get());\n}\n",
         (0, "5\n", ""), RUNTIME,
         mir=(("type.kind", "Cell"), ("meta.method", "CellGet CellSet"), ("meta.builtin", "CellNew"))),
    Case("OK-mir-shared-cell", "공유 셀 인자는 소유자의 저장 위치를 함께 읽고 변경한다",
         "compiler/prototype/mir_lower.cpp (CellAddress/CellRead/CellWrite); review/p1a-semantics/README.md",
         "module m;\nfn bump(r: &Cell<i32>) { r.set(r.get() + 3); }\n"
         "fn main() { let cell = Cell::new(4); let alias = &cell; bump(alias); io::println(cell.get()); }\n",
         (0, "7\n", ""), RUNTIME, mir=(("type.kind", "Ref"),)),
    Case("OK-mir-vec-swap-remove", "Vec::swap_remove extracts an element in O(1) across three engines",
         MIR_BASIS,
         "module m;\nfn main() {\n    var xs = Vec::<i32>::new();\n"
         "    xs.push(10); xs.push(20); xs.push(30);\n"
         "    io::println(xs.swap_remove(0));\n    io::println(xs[0]);\n}\n",
         (0, "10\n30\n", ""), RUNTIME, mir=(("meta.method", "VecSwapRemove"),)),
    Case("OK-mir-cell-replace-into-inner", "Cell::replace and Cell::into_inner transfer ownership",
         MIR_BASIS,
         "module m;\nfn main() {\n    let c = Cell::new(String::from(\"a\"));\n"
         "    io::println(c.replace(String::from(\"b\")));\n    io::println(c.into_inner());\n}\n",
         (0, "a\nb\n", ""), RUNTIME, mir=(("meta.method", "CellReplace CellIntoInner"),)),
    Case("OK-mir-mutex", "Mutex construction, locking, guard operations, and poison state checks",
         MIR_BASIS,
         "module m;\nfn main() {\n    let m = Mutex::new(String::from(\"init\"));\n"
         "    if let Ok(g) = m.lock() { io::println(g.replace(String::from(\"next\"))); }\n"
         "    let m2 = Mutex::new(1);\n    io::println(m2.is_poisoned());\n    m2.clear_poison();\n"
         "    if let Ok(g2) = m2.try_lock() { g2.set(7); io::println(g2.get()); }\n"
         "    if let Ok(v) = m2.into_inner() { io::println(v); }\n}\n",
         (0, "init\nfalse\n7\n7\n", ""), RUNTIME,
         mir=(("meta.builtin", "MutexNew"),
              ("meta.method", "MutexLock MutexTryLock MutexIsPoisoned MutexClearPoison MutexIntoInner "
                              "GuardGet GuardSet GuardReplace"))),
    Case("OK-mir-rwlock", "RwLock construction, shared/exclusive guards, poison state, and into_inner",
         MIR_BASIS,
         "module m;\nfn main() {\n    let rw = RwLock::new(10);\n"
         "    if let Ok(w) = rw.write() { w.set(11); }\n"
         "    if let Ok(r) = rw.read() { io::println(r.get()); }\n"
         "    if let Ok(r2) = rw.try_read() { io::println(r2.get()); }\n"
         "    if let Ok(w2) = rw.try_write() { io::println(w2.replace(15)); }\n"
         "    io::println(rw.is_poisoned());\n    rw.clear_poison();\n"
         "    if let Ok(v) = rw.into_inner() { io::println(v); }\n}\n",
         (0, "11\n11\n11\nfalse\n15\n", ""), RUNTIME,
         mir=(("meta.builtin", "RwLockNew"),
              ("meta.method", "RwLockRead RwLockTryRead RwLockWrite RwLockTryWrite "
                              "RwLockIsPoisoned RwLockClearPoison RwLockIntoInner"))),
    Case("OK-mir-move-closure", "이동 클로저 호출 사이에 자신의 Cell 변경을 보존한다",
         "compiler/prototype/mir_lower.cpp (클로저 캡처 슬롯과 지역 호출); review/p1a-semantics/README.md",
         "module m;\nfn main() {\n    let cell = Cell::new(2);\n"
         "    let advance = move |delta: i32| { cell.set(cell.get() + delta); cell.get() };\n"
         "    io::println(advance(3));\n    io::println(advance(7));\n}\n",
         (0, "5\n12\n", ""), RUNTIME, mir=(("type.kind", "Closure"), ("e.kind", "MoveClosure"))),
    Case("OK-mir-closure", "비캡처 클로저를 지역 이름으로 호출하고 즉시 호출의 매개변수 타입을 추론한다",
         "compiler/prototype/mir_lower.cpp (클로저 지역 바인딩과 호출); docs/02-syntax.md#29-클로저와-파이프라인",
         "module m;\nfn main() {\n    let twice = |n: i32| n + n;\n"
         "    let n: i32 = 3;\n    io::println(twice((|item| item)(n)));\n}\n",
         (0, "6\n", ""), RUNTIME, mir=(("e.kind", "Closure"),)),
    Case("OK-mir-small-unsigned", "u8와 u16은 서로 다른 슬롯이며 부호 없는 확장이 값을 보존한다",
         "docs/02-syntax.md#23-바인딩과-기본-타입",
         "module m;\nfn main() { let small: u8 = 255; let wide = small as u16; io::println(wide); }\n",
         (0, "255\n", ""), RUNTIME, mir=(("type.kind", "UInt8 UInt16"),)),
    Case("OK-mir-u32", "u32는 높은 비트를 보존하고 f64로 무손실 변환한다",
         "docs/02-syntax.md#23-바인딩과-기본-타입",
         "module m;\nfn main() { const WORD: u32 = 65536 * 32768; io::println(WORD as f64); }\n",
         (0, "2147483648\n", ""), RUNTIME, mir=(("type.kind", "UInt32"),)),
    Case("OK-mir-raw-ptr", "형식화된 원시 포인터 매개변수·반환·*mut에서 *const로의 변환을 세 엔진이 낮춘다", MIR_BASIS,
         "module m;\nfn widen(p: *mut u8) -> *const u8 { p as *const u8 }\n"
         "fn main() { io::println(1); }\n",
         (0, "1\n", ""), RUNTIME, mir=(("type.kind", "RawPtr"),)),
    Case("OK-mir-i64-into", "음수 i32의 부호를 넓은 타입에 보존한다",
         "docs/02-syntax.md#23-바인딩과-기본-타입",
         "module m;\nfn main() { let signed: i32 = -15; let widened: i64 = signed.into(); io::println(widened); }\n",
         (0, "-15\n", ""), RUNTIME, mir=(("type.kind", "Int64"), ("meta.method", "Into"))),
    Case("OK-mir-checked-result", "checked conversion and successful propagation produce a byte",
         "docs/02-syntax.md#23-바인딩과-기본-타입",
         "module m;\nfn f() -> Result<void> { let n = u8::try_from(255)?; io::println(n); }\n"
         "fn main() { let _ = f(); }\n",
         (0, "255\n", ""), RUNTIME, mir=(("e.kind", "Propagate"), ("meta.builtin", "TryFromU8"))),
    Case("OK-mir-virtual-clock", "time::sleep_until·time::now와 기한이 지난 task::timeout_at(false)을 세 엔진이 실행한다",
         f"{MIR_BASIS}; docs/usage.md#가상-시계로-타임아웃-재현하기",
         "module m;\nasync fn main() {\n    time::sleep_until(3).await;\n    io::println(time::now());\n"
         "    let done = task::timeout_at(5, async |s| { time::sleep_until(9).await; }).await;\n"
         "    io::println(done);\n    io::println(time::now());\n}\n",
         (0, "3\nfalse\n5\n", ""), RUNTIME,
         mir=(("e.kind", "Timeout"), ("meta.builtin", "SleepUntil ClockNow"))),
    Case("OK-mir-spatial", "Point3::new, Affine::flip_xy와 변환 적용, distance를 세 엔진이 실행한다",
         f"{MIR_BASIS}; docs/usage.md#ras와-lps를-맞춰-거리-계산하기",
         "module m;\nfn main() {\n    let a = Point3::<Lps>::new(1.0[mm], 2.0[mm], 3.0[mm]);\n"
         "    let b = Affine::<Ras, Lps>::flip_xy() * Point3::<Ras>::new(-1.0[mm], -2.0[mm], 7.0[mm]);\n"
         "    io::println(a.distance(b));\n}\n",
         (0, "4 mm\n", ""), RUNTIME,
         mir=(("type.kind", "Point Affine"), ("meta.method", "Distance"), ("meta.builtin", "PointNew AffineFlip"))),
    Case("OK-mir-protected", "Phi::new, Phi::reveal, 원소 타입이 PatientId인 빈 배열, log::info를 세 엔진이 실행한다(PatientId 값을 만드는 생성자는 "
         "없어 배열 원소 타입으로 낮춘다)", f"{MIR_BASIS}; docs/usage.md:499; tests/g2/test_engines.py:1841",
         "module m;\nfn main() {\n    let wrapped = Phi::new(\"sample\");\n    let mapped = wrapped.clone().map(|s| text::byte_len(s) > 0);\n    let _shown = wrapped.reveal(\"audit-tag\");\n    let _flag = mapped.reveal(\"map-tag\");\n    let none: [PatientId; 0] = [];\n"
         "    log::info(f\"accepted {none.len()}\");\n}\n",
         (0, "accepted 0\n", "audit:audit-tag\naudit:map-tag\n"), RUNTIME,
         mir=(
             ("type.kind", "Phi"),
             ("type.kind", "PatientId"),
             ("meta.builtin", "PhiNew LogInfo"),
             ("meta.method", "PhiReveal PhiMap PhiClone"),
         )),
    Case("OK-mir-audit-assert", "trace::audit(stderr)와 성립하는 assert를 세 엔진이 실행한다",
         f"{MIR_BASIS}; docs/usage.md:143 (audit: 줄은 표준 오류)",
         "module m;\nfn main() {\n    trace::audit(\"start\");\n    assert(1 < 2);\n    io::println(\"checked\");\n}\n",
         (0, "checked\n", "audit:start\n"), RUNTIME,
         mir=(("meta.builtin", "TraceAudit Assert"),)),
    Case("OK-mir-dev-hooks", "dev::breakpoint_if와 dev::trace를 세 엔진이 실행하고 인자 부작용을 보존한다",
         f"{MIR_BASIS}; docs/02-syntax.md §2.14 (#103)",
         "module dev.probe;\nfn main() {\n    dev::breakpoint_if(true);\n    dev::trace(\"probe\");\n    io::println(\"ok\");\n}\n",
         (0, "ok\n", ""), RUNTIME,
         mir=(("meta.builtin", "DevBreakpointIf DevTrace"),)),
    Case("OK-mir-code-parse", "loinc::parse 런타임 용어 코드 검증을 세 엔진이 실행한다",
         f"{MIR_BASIS}; #47",
         "module m;\nfn main() {\n    match loinc::parse(\"2345-7\") {\n        Ok(_) => io::println(\"ok\"),\n        Err(_) => io::println(\"err\"),\n    }\n}\n",
         (0, "ok\n", ""), RUNTIME,
         mir=(("meta.builtin", "CodeParse"),)),
    Case("OK-mir-task-supervise", "task::supervise를 세 엔진이 실행하고 실패 통지·재시작을 실행한다",
         f"{MIR_BASIS}; docs/03-safety.md §3.10 (#18)",
         "module m;\nfn on_fail(a: i32) { io::println(a); }\nasync fn child() { assert(false); }\n"
         "async fn main() { io::println(task::supervise(0, 10, child(), on_fail).await); }\n",
         (0, "1\nfalse\n", ""), RUNTIME,
         mir=(("meta.builtin", "TaskSupervise"),)),
    Case("OK-mir-read-line-text", "io::read_line, String::from, 공유 String 대여와 text:: 연산을 세 엔진이 실행한다",
         f"{MIR_BASIS}; docs/usage.md#실행-중-표준-입력에서-읽기",
         "module m;\nfn main() {\n    let line = io::read_line();\n    let row = String::from(text::field(line, \"\\n\", 0));\n"
         "    let view = &row;\n    io::println(text::field(view, \",\", 1));\n    io::println(text::field_count(view, \",\"));\n"
         "    io::println(text::byte_len(view));\n    io::println(text::contains_only(view, \"ab,\"));\n}\n",
         (0, "ba\n2\n5\ntrue\n", ""), RUNTIME, stdin=b"ab,ba\n",
         mir=(("meta.builtin", "ReadLine StringFrom TextField TextFieldCount TextByteLen TextContainsOnly"),)),
    Case("OK-mir-binary-io", "MIR이 바이트·루프백·터미널 자원 타입, 대여 호출과 명시 해제를 낮추고 세 엔진이 실행한다",
         f"{MIR_BASIS}; compiler/prototype/live_io.cpp",
         "module m;\nfn types(listener: &mut TcpListener, stream: &mut TcpStream, term: &mut Terminal) {}\n"
         "fn main() { let data = bytes::new(1); bytes::push(data, 255); "
         "io::println(bytes::get(data, 0)); bytes::drop(data); }\n",
         (0, "255\n", ""), RUNTIME,
         mir=(("type.kind", "Bytes TcpListener TcpStream Terminal"), ("meta.builtin", "LiveIo LiveDrop"))),
    Case("OK-mir-from-absolute", "Cel::from_absolute를 세 엔진이 실행하고 환산 반올림 오차를 그대로 쓴다",
         f"{MIR_BASIS}; examples/temperature.sal",
         "module m;\nfn main() {\n    let t = Cel::from_absolute(300.0[K]);\n    io::println(t);\n}\n",
         (0, "26.850000000000023 Cel\n", ""), RUNTIME,
         mir=(("meta.builtin", "FromAbsolute"),)),
    Case("OK-mir-never-receiver-method", "수신자가 Never인 `.clone()`(검사기가 Method::None으로 남긴다)도 세 엔진이 실행한다. "
         "수신자 블록의 return으로 흐름이 끝나 메서드 switch의 default에 닿지 않는다",
         "compiler/prototype/engine.cpp:2300; compiler/prototype/mir_lower.cpp:862 (if (!live_) return none)",
         "module m;\nfn first() -> i32 {\n    { return 1; }.clone()\n}\nfn main() {\n    io::println(first());\n}\n",
         (0, "1\n", ""), RUNTIME,
         mir=(("type.kind", "Never"), ("e.kind", "Block"), ("meta.method", "None"))),
    Case("OK-mir-strmap-u64", "StrMap과 u64 타입을 세 엔진이 실행한다",
         f"{MIR_BASIS}; tests/prototype/test_map_and_json.py",
         "module m;\nfn main() {\n    let m: StrMap = map::new();\n    map::set(m, \"k\", \"v\");\n"
         "    let n: u64 = 42;\n    io::println(map::get(m, \"k\"));\n    io::println(n);\n    map::drop(m);\n}\n",
         (0, "v\n42\n", ""), RUNTIME,
         mir=(("type.kind", "StrMap UInt64"),)),
    Case("OK-mir-text-extended", "확장 text:: 연산 12종을 세 엔진이 실행한다",
         f"{MIR_BASIS}; tests/prototype/test_ergonomics_text_dx.py",
         "module m;\nfn main() {\n    let s: str = \"  hello,42  \";\n    let t: str = text::trim(s);\n"
         "    io::println(text::starts_with(t, \"he\"));\n    io::println(text::ends_with(t, \"42\"));\n"
         "    io::println(text::contains(t, \",\"));\n    io::println(text::index_of(t, \",\"));\n"
         "    io::println(text::byte_at(t, 0));\n    io::println(text::slice(t, 0, 5));\n"
         "    io::println(text::replace(t, \"hello\", \"hi\"));\n"
         "    io::println(text::parse_i32_ok(\"42\"));\n    io::println(text::parse_i32(\"42\"));\n"
         "    io::println(text::parse_i64_ok(\"99\"));\n    io::println(text::parse_i64(\"99\"));\n}\n",
         (0, "true\ntrue\ntrue\n5\n104\nhello\nhi,42\ntrue\n42\ntrue\n99\n", ""), RUNTIME,
         mir=(("meta.builtin", "TextTrim TextStartsWith TextEndsWith TextContains TextIndexOf TextByteAt TextSlice TextReplace TextParseI32Ok TextParseI32 TextParseI64Ok TextParseI64"),)),
    Case("OK-mir-integer-unit-convert", "RoundingMode와 checked_convert/round_convert를 세 엔진이 실행한다",
         f"{MIR_BASIS}; tests/prototype/test_integer_unit_convert.py",
         "module m;\nfn main() {\n"
         "    let elapsed: i32[ms] = 1500[ms];\n"
         "    let mode: RoundingMode = RoundingMode::HalfUp;\n"
         "    match elapsed.checked_convert::<i32[s]>() {\n"
         "        Option::Some(v) => io::println(v),\n"
         "        Option::None => io::println(\"none\"),\n"
         "    }\n"
         "    match elapsed.round_convert::<i32[s]>(mode) {\n"
         "        Option::Some(v) => io::println(v),\n"
         "        Option::None => io::println(\"none\"),\n"
         "    }\n"
         "}\n",
         (0, "none\n2 s\n", ""), RUNTIME,
         mir=(("type.kind", "RoundingMode"), ("meta.method", "CheckedConvert RoundConvert"))),
    Case("OK-mir-stage7-primitives", "i8, i16, usize와 char 원시 타입을 세 엔진이 실행한다",
         f"{MIR_BASIS}; tests/prototype/test_stage7_primitives.py",
         "module m;\nfn main() {\n"
         "    let a: i8 = -5;\n"
         "    let b: i16 = 300;\n"
         "    let c: usize = 42;\n"
         "    let ch: char = '한';\n"
         "    io::println(f\"{a}:{b}:{c}:{ch}\");\n"
         "}\n",
         (0, "-5:300:42:한\n", ""), RUNTIME,
         mir=(("type.kind", "Int8 Int16 USize Char"), ("e.kind", "Char"))),
    Case("OK-mir-stage7-slices", "공유 및 가변 슬라이스와 슬라이스 메서드를 세 엔진이 실행한다",
         f"{MIR_BASIS}; tests/prototype/test_stage7_slices.py",
         "module m;\n"
         "fn opt_or(o: Option<i32>) -> i32 { match o { Some(v) => v, None => -1 } }\n"
         "fn main() {\n"
         "    var a: [i32; 3] = [10, 20, 30];\n"
         "    let s: &[i32] = &a[1..];\n"
         "    let out = f\"{s.len()}:{s.is_empty()}:{opt_or(s.get(0))}:{opt_or(s.first())}:{opt_or(s.last())}\";\n"
         "    let m: &mut [i32] = &mut a[..2];\n"
         "    m[0] = 99;\n"
         "    io::println(f\"{out}:{a[0]}\");\n"
         "}\n",
         (0, "2:false:20:20:30:99\n", ""), RUNTIME,
         mir=(("type.kind", "Slice"),
              ("meta.method", "SliceLen SliceIsEmpty SliceGet SliceFirst SliceLast"))),
    Case("OK-mir-phase2b-refs-fn-async-mut", "일반 참조(&T/&mut T), 함수 포인터(fn)와 즉시 await async &mut self를 실행한다",
         f"{MIR_BASIS}; tests/run/declarative/phase2b_refs_fn_async_mut.sal",
         "module m;\n"
         "fn inc(x: i32) -> i32 { x + 1 }\n"
         "fn apply(f: fn(i32) -> i32, r: &mut i32) -> i32 { *r = f(*r); *r }\n"
         "struct Counter { v: i32; async fn add(&mut self, n: i32) -> i32 { time::sleep_until(1).await; self.v += n; self.v } }\n"
         "async fn main() {\n"
         "    var x = 10;\n"
         "    let f: fn(i32) -> i32 = inc;\n"
         "    let a = apply(f, &mut x);\n"
         "    var c = Counter { v: a };\n"
         "    let b = c.add(5).await;\n"
         "    io::println(f\"{x}:{b}\");\n"
         "}\n",
         (0, "11:16\n", ""), RUNTIME,
         mir=(("type.kind", "FnPtr"),)),
    Case("OK-mir-phase2c-box-and-raw-ptr", "Box::new·Box.clone과 FFI 경계 원시 포인터·슬라이스 생성을 MIR·네이티브 두 엔진이 실행한다",
         f"{MIR_BASIS}; tests/prototype/test_phase2c_box_vec_ptr_json.py",
         "module m;\nfn main() {\n"
         "    let b = Box::new(10);\n"
         "    let b2 = b.clone();\n"
         "    var arr: [i32; 2] = [*b, *b2];\n"
         "    let p_c: *const i32 = ptr::from_ref(&arr[0]);\n"
         "    let p_m: *mut i32 = ptr::from_mut(&mut arr[1]);\n"
         "    let n_c: *const u8 = ptr::null::<u8>();\n"
         "    let n_m: *mut u8 = ptr::null_mut::<u8>();\n"
         "    let p_cast: *const u8 = p_c.cast::<u8>();\n"
         "    #[safety(\"MIR catalog raw pointer slice and null check\")]\n"
         "    unsafe {\n"
         "        let len2: usize = 2;\n"
         "        let len1: usize = 1;\n"
         "        let s1: &[i32] = slice::from_raw_parts(p_c, len2);\n"
         "        let s2: &mut [i32] = slice::from_raw_parts_mut(p_m, len1);\n"
         "        s2[0] = *p_c + 5;\n"
         "        io::println(f\"{s1[0]}:{arr[1]}:{n_c.is_null()}:{n_m.is_null()}:{p_cast.is_null()}\");\n"
         "    }\n"
         "}\n",
         (0, "10:15:true:true:false\n", ""), RUNTIME,
         mir=(("meta.builtin", "BoxNew PtrFromRef PtrFromMut PtrNull PtrNullMut SliceFromRawParts SliceFromRawPartsMut"),
              ("meta.method", "BoxClone PtrCast PtrIsNull"))),
    Case("OK-mir-phase3-pinned-secret", "힙 고정 Secret<T>·정규화 PatientId·코호트 Phi 집계·Code.as_str를 MIR·네이티브 두 엔진이 실행한다",
         f"{MIR_BASIS}; tests/prototype/test_phase3_secret_phi_dogfooding.py",
         "module m;\nfn main() {\n"
         "    let s1 = Secret::new(\"alpha-key\");\n"
         "    let s2 = Secret::new(\"alpha-key\");\n"
         "    let _ = s1.try_mlock();\n"
         "    let p1 = PatientId::new(\"  MRN-42  \");\n"
         "    let phi = Phi::new(\"MRN-42\");\n"
         "    let p2 = PatientId::from_phi(&phi);\n"
         "    let code = loinc!(\"2345-7\");\n"
         "    let cohort: [Phi<i32>; 3] = [Phi::new(10), Phi::new(20), Phi::new(5)];\n"
         "    let cnt = Phi::aggregate_count(&cohort, 3).unwrap_or(0);\n"
         "    let total = Phi::aggregate_sum_i32(&cohort, 3).unwrap_or(0);\n"
         "    io::println(f\"{s1.ct_eq(&s2)}:{s1.byte_len()}:{s1.is_empty()}:{p1.matches(&p2)}:{p1.is_empty()}:{code.as_str()}:{cnt}:{total}\");\n"
         "}\n",
         (0, "true:9:false:true:false:2345-7:3:35\n", ""), RUNTIME,
         mir=(("type.kind", "Secret"),
              ("meta.builtin", "SecretNew PatientIdNew PatientIdFromPhi PhiAggregateCount PhiAggregateSumI32"),
              ("meta.method", "SecretCtEq SecretByteLen SecretIsEmpty SecretTryMlock PatientIdMatches PatientIdIsEmpty CodeAsStr"))),
    Case("OK-mir-checked-div", "실수·단위 수량·정수의 .checked_div()를 MIR·네이티브 두 엔진이 실행한다",
         f"{MIR_BASIS}; tests/prototype/test_wave2_claim_subscopes.py",
         "module m;\nfn main() {\n"
         "    let a = 7.5.checked_div(2.5).unwrap_or(-1.0);\n"
         "    let b = 1.0.checked_div(0.0).is_none();\n"
         "    let c = 10.checked_div(3).unwrap_or(-1);\n"
         "    io::println(f\"{a}:{b}:{c}\");\n"
         "}\n",
         (0, "3:true:3\n", ""), RUNTIME,
         mir=(("meta.method", "CheckedDiv"),)),
)

DOCUMENTATION_CASES = (
    Case("E_DOC_FRAGMENT-omitted-field", "생략 구조체의 필드가 쓰인 위치와 fragment 표지 요구를 보고한다",
         "docs/08-roadmap.md §8.6", None,
         (1, "", "$SRC:3:31: [E_DOC_FRAGMENT] field `count` of struct `Sample` needs its omitted declaration. "
          "Declare the field or mark the document example as a fragment\n"),
         commands=("check --library --doc-omissions --stdin",),
         stdin=b"module doc;\nstruct Sample { ... }\nfn f(sample: Sample) { sample.count; }\n"),
    Case("OK-doc-omissions-generic-method", "문서 검사에서는 시험 특수화도 생략 본문을 받는다. 부르지 않은 제네릭 메서드 "
         "안의 `struct L { ... }`를 E_SYNTAX로 거부하지 않는다",
         "compiler/prototype/engine.cpp (probe_generic_definition의 doc_omissions_)", None, (0, "", ""),
         commands=("check --library --doc-omissions --stdin",),
         stdin=b"module doc;\nstruct Probe { fn f<T>(&self, v: T) -> T { struct L { ... } v } }\n"),
)


# ----- 표 등록부 ------------------------------------------------------------------------------------
# 시험 메서드 이름 → 그 메서드가 실행하는 사례 표.
#   test_case_tables_are_registered  모듈의 Case 표는 모두 정확히 한 번 여기에 있고, 여기의 이름은 모두 unittest가 수집하는
#                                    시험 메서드다(새 TestLoader의 getTestCaseNames. -k 실행 필터를 받지 않는다).
#   row·exact·tearDown               실행 시점에 센다. 행마다 commands의 명령 수만큼 정확 대조를 했는지 그 행의 끝에서 보고,
#                                    시험 메서드가 끝나면 등록한 표의 행이 모두 차례대로 그렇게 대조됐는지 본다.
# 메타 시험(코드 대조 등)이 보는 사례도 이 등록부에서 모은다(all_cases). 그래서 실행하지 않는 표의 코드는 셀 수 없다.
SUITES = {
    "test_lexer": (LEXER_CASES,),
    "test_parser": (PARSER_CASES,),
    "test_types": (TYPE_CASES,),
    "test_names": (NAME_CASES,),
    "test_match_unit_space_phi_move": (MATCH_CASES, UNIT_CASES, SPACE_CASES, PHI_CASES, MOVE_CASES),
    "test_modules": (MODULE_CASES,),
    "test_project_manifest": (PROJECT_CASES,),
    "test_runtime": (RUNTIME_CASES,),
    "test_max_errors": (MAX_ERRORS_CASES,),
    "test_documentation": (DOCUMENTATION_CASES,),
    "test_mir_lowers_every_enum_value": (MIR_CASES,),
}


def case_tables():
    """모듈 전역의 사례 표(비어 있지 않고 원소가 모두 Case인 튜플)를 이름과 함께 돌려준다."""
    return {name: value for name, value in globals().items()
            if isinstance(value, tuple) and value and all(isinstance(item, Case) for item in value)}


def all_cases():
    """등록부의 모든 사례다(등록 순서)."""
    return tuple(case for tables in SUITES.values() for table in tables for case in table)


def substitute(text, places):
    """원본 텍스트의 자리표시자만 한 번에 바꾼다. 넣은 경로 안의 `$DIR`·`$SRC` 같은 글자는 다시 바꾸지 않는다."""
    pattern = "|".join(re.escape(key) for key in sorted(places, key=len, reverse=True))
    return re.sub(pattern, lambda match: places[match.group()], text)


# ----- 메타 시험의 예외 목록 ---------------------------------------------------------------------------

PLANNED = {  # spec/diagnostics.md 표에 있으나 아직 구현하지 않았다. 구현되면 소스에 나타나 시험이 실패한다.
}
NOT_CATALOGUED = {  # 소스에 있지만 이 카탈로그에서 출력으로 고정하지 않는 코드와 이유
    "E_DEBUG": "디버거 조건식 평가의 내부 신호다(compiler/prototype/mir_vm.cpp:247). 위치 없이 던지고 디버거가 받아 처리하며 "
               "사용자 진단 형식으로 나오지 않는다",
    "E_MIR": "MIR 낮춤이 받지 못하는 구성에 compiler/prototype/mir_lower.cpp:13 unsupported()가 낸다. 출력으로 고정한 사례는 "
             "없다. 대신 test_mir_lowers_every_enum_value(MIR_CASES)가 네 switch 열거형의 현재 값 각각의 대표 구성 하나가 세 "
             "엔진(AST·MIR·네이티브)에서 E_MIR 없이 실행됨을, test_mir_cases_cover_each_value_once가 열거값과 행의 일대일 대응을, "
             "test_e_mir_literal_count가 소스의 \"E_MIR\" 리터럴 수를 본다. Affine 자기 변환은 공통 검사기가 E_SPACE로 먼저 "
             "거부한다(E_SPACE-affine-self-map, E_SPACE-affine-self-type). 어떤 입력으로도 E_MIR에 닿지 않는다는 보장은 아니다",
}

# 묶음 B(tests/prototype/test_cli_contract.py)가 정확한 stdout·stderr를 고정하는 코드와, 그 코드를 내는 묶음 B 사례 하나다.
# 접두사만으로 면제하지 않는다. 소스에 새 E_TEST_·E_TRACE_·E_IMPACT_ 코드가 생기면 묶음 B에 사례를 더하고 여기에 적을 때까지
# test_every_source_code_is_catalogued_or_excepted가 실패한다. test_bundle_b_matches_cli_contract가 이 표를 묶음 B가
# 실행하는 사례(묶음 B의 SUITES 등록부)의 기대 출력에서 뽑은 코드 집합과 정확히 대조한다.
CLI_CONTRACT = Path(__file__).resolve().with_name("test_cli_contract.py")
DELEGATED_PREFIXES = ("E_TEST_", "E_TRACE_", "E_IMPACT_")
BUNDLE_B = {
    "E_IMPACT_GIT": "E_IMPACT_GIT-unknown-revision",
    "E_TEST_DIFF": "E_TEST_DIFF-both",
    "E_TEST_INPUT": "E_TEST_INPUT-text",
    "E_TEST_NONE": "E_TEST_NONE-filter",
    "E_TEST_RESULT": "test-text-mixed",
    "E_TEST_TOOL": "E_TEST_TOOL-unreadable",
    "E_TRACE_CONFLICT": "trace-text-issues",
    "E_TRACE_DUPLICATE_TEST_ID": "E_TRACE_DUPLICATE_TEST_ID",
    "E_TRACE_EMPTY": "E_TRACE_EMPTY",
    "E_TRACE_EVIDENCE": "E_TRACE_EVIDENCE",
    "E_TRACE_EVIDENCE_FAILED": "E_TRACE_EVIDENCE_FAILED",
    "E_TRACE_EVIDENCE_UNKNOWN_ID": "E_TRACE_EVIDENCE_UNKNOWN_ID",
    "E_TRACE_IMPLEMENTATION": "trace-requirements-missing-id",
    "E_TRACE_INVENTORY": "E_TRACE_INVENTORY",
    "E_TRACE_IO": "E_TRACE_IO-source",
    "E_TRACE_PUBLIC": "trace-text-issues",
    "E_TRACE_TEST": "trace-text-issues",
}


def load_cli_contract():
    """묶음 B를 모듈로 가져온다. 평가된 사례 값을 읽으므로 pins 설명 속의 코드 이름은 세지 않는다."""
    spec = importlib.util.spec_from_file_location("salus_cli_contract_cases", CLI_CONTRACT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def cli_contract_codes(module):
    """묶음 B가 실제로 실행하는 사례(SUITES 등록부의 표)의 기대 stdout·stderr에 나오는 진단 코드마다 그 코드를 내는
    사례 id 집합이다. 텍스트 진단의 `[E_…]`와 JSON 보고서의 `"code":"E_…"`를 모두 센다. 등록부에 없는 표는 세지 않는다.
    묶음 B는 등록한 표를 끝까지 실행하지 않은 시험 메서드를 실패시키고, 등록하지 않은 Cli 표가 있으면 실패한다."""
    codes = {}
    for case in (case for tables in module.SUITES.values() for table in tables for case in table):
        for text_code, json_code in re.findall(r'\[(E_[A-Z0-9_]+)\]|"code":"(E_[A-Z0-9_]+)"', case.stdout + case.stderr):
            codes.setdefault(text_code or json_code, set()).add(case.id)
    return codes


# ----- E_MIR: 열거값과 실행 행의 대응 ------------------------------------------------------------------
# MIR 낮춤(compiler/prototype/mir_lower.cpp)의 네 switch가 나누는 열거형이다. 이 카탈로그는 소스의 모양(case 배치,
# 가드의 위치)을 대조하지 않는다. 대신 열거값마다 그 값을 담은 대표 프로그램 하나를 MIR로 실행하고(MIR_CASES),
# 헤더의 현재 열거값 목록과 그 행들이 일대일인지 본다(test_mir_cases_cover_each_value_once).


class MirSwitch(NamedTuple):
    subject: str  # mir_lower.cpp의 `switch (subject)`. MIR_CASES의 mir가 이 이름으로 값을 배정한다.
    header: str   # 열거형을 선언한 헤더(저장소 기준)
    enum: str     # 열거형 이름. `구조체::이름`이면 그 구조체 안의 선언이다.


MIR_SWITCHES = (
    MirSwitch("type.kind", "compiler/prototype/typeck/analysis.hpp", "Kind"),
    MirSwitch("e.kind", "compiler/prototype/frontend/syntax.hpp", "Expr::Kind"),
    MirSwitch("meta.method", "compiler/prototype/typeck/analysis.hpp", "Method"),
    MirSwitch("meta.builtin", "compiler/prototype/typeck/analysis.hpp", "Builtin"),
)
# 컴파일러 소스 전체의 "E_MIR" 문자열 리터럴 위치별 개수다. 지금은 mir_lower.cpp의 unsupported() 본문 하나다.
E_MIR_LITERALS = {"mir_lower.cpp": 1}
# 주석만 지우고 문자열·문자 리터럴은 그대로 둔다(without_comments).
CPP_COMMENT = re.compile(r""""(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'|//[^\n]*|/\*.*?\*/""", re.S)


def without_comments(text):
    """C++ 주석을 공백 하나로 바꾸고 문자열·문자 리터럴은 그대로 둔다. enum_values는 열거형 본문의 주석을,
    source_codes와 test_e_mir_literal_count는 주석 속의 "E_…" 글자를 무시하려고 쓴다."""
    return CPP_COMMENT.sub(lambda m: m.group() if m.group()[0] in "\"'" else " ", text)


def compiler_sources():
    """compiler/prototype의 C++ 소스·헤더 {파일 이름: 내용}이다."""
    proto = ROOT / "compiler/prototype"
    return {
        path.name: path.read_text(encoding="utf-8")
        for path in sorted(proto.rglob("*.[ch]pp"))
        if not any(part == "third_party" or part.startswith("build") for part in path.relative_to(proto).parts[:-1])
    }


def source_codes():
    """컴파일러 소스의 "E_…" 문자열 리터럴 집합이다(parse.cpp의 kSyntaxCode 포함). 주석 속 글자는 세지 않는다."""
    codes = set()
    for text in compiler_sources().values():
        codes |= set(re.findall(r'"(E_[A-Z0-9_]+)"', without_comments(text)))
    return codes


def enum_values(header, name):
    """헤더에서 `enum class 이름 { … }`의 열거값을 선언 순서로 돌려준다. 헤더 전체를 해석하지 않고 그 열거형의 본문
    (여는 중괄호부터 첫 닫는 중괄호까지. 열거형 본문에는 중괄호가 없다)만 읽으므로 다른 선언의 모양에 영향받지 않는다.
    `구조체::이름`이면 `struct 구조체 {` 뒤, 다음 struct 선언 전에 나오는 선언이어야 하고, 아니면 헤더에 하나뿐이어야 한다."""
    text = without_comments((ROOT / header).read_text(encoding="utf-8"))
    owner, _, enum = name.rpartition("::")
    starts = [m.end() for m in re.finditer(rf"\benum\s+class\s+{enum}\b[^;{{]*\{{", text)]
    if owner:
        structs = [(m.start(), m.group(1)) for m in re.finditer(r"\bstruct\s+(\w+)\b[^;{]*\{", text)]
        inside = [(at, structs[i + 1][0] if i + 1 < len(structs) else len(text))
                  for i, (at, struct) in enumerate(structs) if struct == owner]
        if len(inside) != 1:
            raise AssertionError(f"{header}에서 struct {owner}을 하나로 찾지 못했다")
        starts = [at for at in starts if inside[0][0] < at < inside[0][1]]
    if len(starts) != 1:
        raise AssertionError(f"{header}에서 enum class {name}을 하나로 찾지 못했다")
    body = text[starts[0]:text.index("}", starts[0])]
    return [m.group(1) for m in (re.match(r"\s*([A-Za-z_]\w*)", item) for item in body.split(",")) if m]


def spec_text():
    return (ROOT / "spec/diagnostics.md").read_text(encoding="utf-8")


def catalog_codes():
    """이 카탈로그가 실행하는 사례(등록부)의 기대 stderr에 나오는 진단 코드 집합이다."""
    return {code for case in all_cases() for code in re.findall(r"\[(E_[A-Z0-9_]+)\]", case.expect[2])}


class DiagnosticsCatalog(unittest.TestCase):
    maxDiff = None

    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="salus catalog ")
        self.addCleanup(scratch.cleanup)
        self.dir = Path(scratch.name).resolve()
        self.compared, self.entered, self.verified = 0, 0, []  # 실행 계수(row·exact·tearDown)

    # ----- 실행 계수: 표의 각 행을 실제로 대조했는지 실행 시점에 센다 -----
    def tearDown(self):
        # 실패한 행이 있으면(failfast로 멈춘 경우 포함) 그 실패가 원인이므로 다시 세지 않는다. 행 밖에서 난 실패는
        # 이 검사가 한 번 더 셀 수 있다.
        if self.entered == len(self.verified):
            want = [case.id for table in SUITES.get(self._testMethodName, ()) for case in table]
            self.assertEqual(self.verified, want, "등록한 표의 행을 모두 정확 대조하지 않았다")

    @contextlib.contextmanager
    def row(self, case, need):
        """사례 한 행을 subTest로 감싼다. 본문이 실패 없이 끝나면 그 안의 정확 대조(exact) 횟수가 need(1 이상)와 같은지
        보고 그 행을 대조한 것으로 적는다."""
        self.entered += 1
        with self.subTest(case.id, pins=case.pins, basis=case.basis):
            start = self.compared
            yield
            done = self.compared - start
            self.assertTrue(need >= 1 and done == need, f"정확 대조 {done}회, 기대 {need}회(1회 이상)")
            self.verified.append(case.id)

    def exact(self, got, want, msg=None):
        """컴파일러·실행 파일 출력의 정확 대조다. row가 행마다 횟수를 센다."""
        self.assertEqual(got, want, msg)
        self.compared += 1

    def call(self, argv, stdin=b""):
        result = subprocess.run([str(a) for a in argv], input=stdin, capture_output=True, timeout=60)
        decode = lambda data: data.decode("utf-8", "surrogateescape")  # 잘못된 UTF-8 바이트도 그대로 대조한다.
        return result.returncode, decode(result.stdout), decode(result.stderr)

    def prepare(self, case):
        """사례 디렉터리에 추가 파일과 시작 파일을 쓰고 (디렉터리, 시작 파일 경로)를 돌려준다."""
        root = self.dir / case.id
        root.mkdir()
        for relative, text in case.files:
            path = root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text, encoding="utf-8")
        entry = root / case.name
        if isinstance(case.source, bytes):
            entry.write_bytes(case.source)
        elif case.source is not None:
            entry.write_text(case.source, encoding="utf-8")
        return root, entry

    def outcome(self, command, root, entry, case):
        if command in ("build", "native"):
            exe = root / "native exe"
            built = self.call([BINARY, "build", "-o", exe, entry])
            self.assertEqual(exe.exists(), built[0] == 0, "실패한 빌드는 산출물을 남기지 않는다")
            if command == "build":
                return built
            self.assertEqual(built, (0, "", ""), "실행 진단 사례는 빌드에 성공해야 한다")
            return self.call([exe], case.stdin)
        tail = [entry] if case.path_arg else []
        return self.call([BINARY, *command.split(), *tail], case.stdin)

    def run_registered(self):
        """등록부가 이 시험 메서드에 준 표를 모두 실행한다. 행마다 commands의 명령 하나에 정확 대조 한 번이다."""
        for case in (case for table in SUITES[self._testMethodName] for case in table):
            with self.row(case, len(case.commands)):
                root, entry = self.prepare(case)
                code, stdout, stderr = case.expect
                want = (code, stdout, substitute(stderr, {"$SRC": str(entry), "$DIR": str(root)}))
                if "native" in case.commands:  # 실행 진단은 정적 검사를 조용히 통과한다.
                    self.assertEqual(self.outcome("check", root, entry, case), (0, "", ""), "check")
                for command in case.commands:
                    self.exact(self.outcome(command, root, entry, case), want, command)

    # 사례 표는 SUITES에 적고, 각 메서드는 run_registered로 자기 이름에 등록된 표만 실행한다.
    def test_lexer(self):
        self.run_registered()

    def test_parser(self):
        self.run_registered()

    def test_types(self):
        self.run_registered()

    def test_names(self):
        self.run_registered()

    def test_match_unit_space_phi_move(self):
        self.run_registered()

    def test_modules(self):
        self.run_registered()

    def test_project_manifest(self):
        self.run_registered()

    def test_runtime(self):
        self.run_registered()

    def test_max_errors(self):
        self.run_registered()

    def test_documentation(self):
        self.run_registered()

    def test_mir_lowers_every_enum_value(self):
        """MIR_CASES: 네 열거형의 현재 값 각각의 대표 구성 하나가 세 엔진(AST·MIR·네이티브)에서 E_MIR 없이 정해진 출력을 낸다. 어떤 입력으로도
        E_MIR에 닿지 않는다는 보장은 아니다(같은 값의 다른 구성이나 이 행들이 지나지 않는 경로는 보지 않는다)."""
        self.run_registered()

    def test_p1a_ui_baseline(self):
        manifest = json.loads((ROOT / "tests/ui/p1a-baseline.json").read_text(encoding="utf-8"))
        self.assertEqual(manifest["version"], 1)
        self.assertRegex(manifest["prototype_commit"], r"\A[0-9a-f]{40}\Z")
        self.assertCountEqual([row["code"] for row in manifest["cases"]],
                              ["E_UNIT", "E_SPACE", "E_PHI", "E_MOVE"])
        cases = {case.id: case for case in all_cases()}
        for row in manifest["cases"]:
            with self.subTest(row["case"]):
                case = cases[row["case"]]
                self.assertIn("check", case.commands)
                self.assertEqual(sha256(case.source.encode("utf-8")).hexdigest(), row["source_sha256"])
                code, stdout, stderr = case.expect
                self.assertEqual((code, stdout), (1, ""))
                self.assertEqual(sha256(stderr.encode("utf-8")).hexdigest(), row["stderr_template_sha256"])
                line, column = row["line"], row["column"]
                self.assertTrue(case.source.splitlines()[line - 1][column - 1:].startswith(row["anchor"]))
                self.assertTrue(stderr.startswith(f"$SRC:{line}:{column}: [{row['code']}] "))
                root, entry = self.prepare(case)
                want = (code, stdout, substitute(stderr, {"$SRC": str(entry)}))
                self.assertEqual(self.outcome("check", root, entry, case), want)

                repair = row["repair"]
                self.assertEqual(case.source.count(repair["before"]), 1)
                repaired = case.source.replace(repair["before"], repair["after"])
                entry.write_bytes(repaired.encode("utf-8"))
                self.assertEqual(self.outcome("check", root, entry, case), (0, "", ""))

    # ----- 메타 시험 ---------------------------------------------------------------------------------

    def test_case_tables_are_registered(self):
        """정의만 하고 실행하지 않는 사례 표가 없다. 모듈의 Case 표는 SUITES에 정확히 한 번 등록되어 있고,
        SUITES의 모든 표는 모듈 전역 표이며, SUITES의 이름은 모두 이 클래스의 시험 메서드다."""
        tables = case_tables()
        registered = [table for tables_of in SUITES.values() for table in tables_of]
        for name, table in tables.items():
            with self.subTest(name):
                self.assertEqual(sum(table is t for t in registered), 1, "SUITES에 정확히 한 번 등록한다")
        self.assertEqual(len(registered), len(tables), "SUITES에 모듈 전역 Case 표가 아닌 것이 있다")
        self.assertLessEqual(set(SUITES), set(unittest.TestLoader().getTestCaseNames(type(self))),
                             "SUITES의 이름이 unittest가 수집하는 시험 메서드가 아니다")

    def test_case_ids_are_unique_and_name_their_code(self):
        ids = [case.id for case in all_cases()]
        self.assertEqual(sorted(set(ids)), sorted(ids), "사례 id가 겹친다")
        for case in all_cases():
            with self.subTest(case.id):
                codes = re.findall(r"\[(E_[A-Z0-9_]+)\]", case.expect[2])
                prefix = case.id.split("-", 1)[0]
                if case.expect[0] == 0:
                    self.assertEqual((prefix, codes), ("OK", []))
                else:
                    self.assertEqual(prefix, codes[0], "id의 코드와 첫 진단의 코드가 다르다")
                    self.assertTrue(case.pins and case.basis)

    def test_every_source_code_is_catalogued_or_excepted(self):
        """새 진단 코드가 시험 없이 컴파일러에 추가되면 실패한다."""
        missing = {code for code in source_codes()
                   if code not in catalog_codes() and code not in NOT_CATALOGUED and code not in BUNDLE_B}
        self.assertEqual(missing, set(), "이 카탈로그에 사례를 추가하거나 이유를 붙여 예외 목록에 둔다")

    def test_bundle_b_matches_cli_contract(self):
        """BUNDLE_B는 묶음 B가 실행하는 사례의 기대 출력에 나오는 E_TEST_·E_TRACE_·E_IMPACT_ 코드 집합과 정확히 같고,
        소스의 그 접두사 코드 집합과도 같다. 적어 둔 사례 id는 실제로 그 코드를 출력하는 묶음 B 사례다."""
        module = load_cli_contract()
        self.assertLessEqual(set(module.SUITES), set(unittest.TestLoader().getTestCaseNames(module.CliContract)),
                             "묶음 B 등록부의 이름이 unittest가 수집하는 시험 메서드가 아니다")
        cli = cli_contract_codes(module)
        self.assertTrue(cli, "묶음 B의 사례 표를 읽지 못했다")
        self.assertEqual(set(BUNDLE_B), {code for code in cli if code.startswith(DELEGATED_PREFIXES)},
                         "묶음 B의 기대 출력에 나오는 코드와 BUNDLE_B가 다르다")
        self.assertEqual(set(BUNDLE_B), {code for code in source_codes() if code.startswith(DELEGATED_PREFIXES)},
                         "소스의 위임 접두사 코드에 묶음 B 사례를 더하고 BUNDLE_B에 적는다")
        for code, case_id in BUNDLE_B.items():
            with self.subTest(code):
                self.assertIn(case_id, cli.get(code, set()))

    def test_spec_tables_match_source_and_catalog(self):
        text = spec_text()
        table = set(re.findall(r"^\| `(E_[A-Z0-9_]+)`", text, re.M))
        source = source_codes()
        # 표의 코드 중 계획 단계가 아닌 것은 모두 구현되어 있고, 계획 단계 코드는 아직 소스에 없다.
        self.assertEqual(table - source, set(PLANNED))
        self.assertEqual(set(PLANNED) & source, set(), "계획 코드가 구현되었다. PLANNED에서 빼고 사례를 추가한다")
        # 표의 코드는 카탈로그가 다루거나 예외 목록에 있다.
        self.assertEqual({c for c in table if c not in catalog_codes()}, set(PLANNED) | {"E_MIR"})
        # 카탈로그가 다루는 코드는 모두 spec/diagnostics.md에 적혀 있다(표 또는 본문).
        self.assertEqual(catalog_codes() - set(re.findall(r"E_[A-Z0-9_]+", text)), set())

    def test_exception_lists_are_not_stale(self):
        source, covered = source_codes(), catalog_codes()
        for code, reason in NOT_CATALOGUED.items():
            with self.subTest(code, reason=reason):
                self.assertIn(code, source, "소스에서 사라진 코드는 예외 목록에서 뺀다")
                self.assertNotIn(code, covered, "사례가 생긴 코드는 예외 목록에서 뺀다")
        for code in BUNDLE_B:
            with self.subTest(code):
                self.assertIn(code, source, "소스에서 사라진 코드는 BUNDLE_B에서 뺀다")
                self.assertNotIn(code, covered, "이 카탈로그가 사례를 갖게 된 코드는 BUNDLE_B에서 뺀다")

    def test_e_mir_literal_count(self):
        """컴파일러 소스 전체(compiler/prototype의 *.cpp·*.hpp)에서 "E_MIR" 문자열 리터럴이 나오는 파일과 횟수다. E_MIR을
        내는 새 경로(새 throw 등)가 생기면 이 수가 바뀌어 검토 신호가 된다. 주석을 지운 뒤(CPP_COMMENT) 리터럴 글자 그대로
        세므로 주석 속의 "E_MIR"과 공백·줄바꿈·서식과 무관하다.
        보장하지 않는 것: 기존 unsupported()를 새로 부르는 경로는 이 수를 바꾸지 않는다(MIR_CASES가 지나는 경로라면 그 실행이
        잡는다)."""
        code = {name: without_comments(text) for name, text in compiler_sources().items()}
        found = {name: text.count('"E_MIR"') for name, text in code.items() if '"E_MIR"' in text}
        self.assertEqual(found, E_MIR_LITERALS, "E_MIR을 내는 곳이 바뀌었다. MIR_CASES와 NOT_CATALOGUED의 E_MIR 설명을 검토한다")

    def test_mir_cases_cover_each_value_once(self):
        """MIR_CASES의 mir가 MIR_SWITCHES 네 열거형의 현재 값을 하나도 빠짐없이, 값마다 정확히 한 행에 배정한다. 헤더에
        열거값이 생기면 그 값을 담은 세 엔진(AST·MIR·네이티브) 실행 사례를 더할 때까지 실패한다. 행은 모두 RUNTIME(세 엔진)을
        실행하고 성공(종료 코드 0)을 기대한다. Affine 자기 변환은 공통 검사기가 E_SPACE로 먼저 거부하므로 그 두 행도 MIR에서 실행한다.
        보장하지 않는 것: 행의 프로그램이 배정한 값의 switch에 실제로 닿는다는 것(작성할 때 사본으로 확인했다. MIR_CASES 앞
        주석)과 같은 값의 다른 구성이 E_MIR에 닿지 않는다는 것."""
        subjects = {row.subject: row for row in MIR_SWITCHES}
        assigned = {subject: [] for subject in subjects}
        for case in MIR_CASES:
            with self.subTest(case.id):
                self.assertTrue(case.mir, "MIR_CASES의 행은 맡은 열거값을 적는다")
                self.assertEqual(case.commands, RUNTIME, "MIR_CASES의 모든 행은 세 엔진(RUNTIME)에서 실행한다")
                self.assertEqual(case.expect[0], 0)
                for subject, names in case.mir:
                    self.assertIn(subject, subjects)
                    assigned[subject] += [(name, case.id) for name in names.split()]
        for subject, row in subjects.items():
            with self.subTest(subject):
                names = [name for name, _ in assigned[subject]]
                self.assertEqual(sorted(names), sorted(enum_values(row.header, row.enum)),
                                 "열거값마다 정확히 한 행이 맡는다(빠진 값·겹친 값·없는 값)")
        others = [case.id for case in all_cases() if case.mir and not any(case is m for m in MIR_CASES)]
        self.assertEqual(others, [], "mir는 MIR_CASES에서만 쓴다")
        by_id = {case.id: case for case in all_cases()}
        for case_id in ("E_SPACE-affine-self-map", "E_SPACE-affine-self-type"):
            with self.subTest(case_id):
                self.assertIn("run --engine mir", by_id[case_id].commands)


if __name__ == "__main__":
    # 첫 인수가 있는 파일이면 컴파일러 경로다. 그 밖의 인수(시험 이름·-k 등)는 unittest에 그대로 넘긴다. 첫 인수가 옵션이
    # 아니고 경로 구분자가 들었는데 파일이 아니면 시험 이름으로 넘기지 않고(unittest의 AttributeError 대신) 이유를 말하고 멈춘다.
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        BINARY = Path(sys.argv.pop(1)).resolve()
    elif len(sys.argv) > 1 and not sys.argv[1].startswith("-") and "/" in sys.argv[1]:
        sys.exit(f"컴파일러 실행 파일이 아니다(없거나 디렉터리다): {sys.argv[1]}")
    unittest.main(verbosity=2)
