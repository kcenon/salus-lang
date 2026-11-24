"""프런트엔드 CLI golden: 렉서 경계(줄 끝·열·UTF-8·BOM), fmt 서식, fmt --editor JSON, inspect JSON.

사례마다 입력 바이트와 정확한 종료 코드·stdout·stderr 바이트를 고정한다. 기대값은 손으로 적은 리터럴이다.
fmt 사례는 같은 결과에 fmt를 다시 적용해도 바뀌지 않는지(멱등), --check가 결과에 0, 바뀌는 입력에 1을
돌려주는지도 함께 본다. inspect 사례는 파일 경로와 --stdin 두 경로가 같은 JSON을 내는지 본다.

진단의 행·열은 유니코드 스칼라 값으로 센다(spec/diagnostics.md:22). inspect는 편집기 경계라서 UTF-16 코드 단위로
쓴다(compiler/prototype/editor_text.hpp:11). pins에 "결함 의심"이 있는 사례는 현재 동작을 고정한 것이며, 고치면
기대값을 함께 바꾼다. 사용법 오류 문구와 --indent-width 수락 경계는 다른 묶음이 다룬다.

    python3 -IB tests/prototype/test_frontend_golden.py [salus 실행 파일]
"""
import contextlib
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import NamedTuple, Tuple

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
Outcome = Tuple[int, bytes, bytes]  # (종료 코드, stdout, stderr) 바이트 그대로. b"$SRC"는 소스 경로로 바뀐다.

LSP = "LSP 3.17 Position·줄 끝(CR, LF, CRLF)"
COLUMNS = "spec/diagnostics.md:22 (행·열은 유니코드 스칼라 값), docs/usage.md:1358"
FMT = "docs/usage.md#소스-서식-지정하기, editors/vscode/README.md#salus-문서-서식-지정"
EDITOR_JSON = "compiler/prototype/main.cpp:199 ({\"salusFormat\":1,\"text\":…}), compiler/prototype/editor_text.hpp:42"
INSPECT = "docs/usage.md#편집-중-선언과-타입-확인하기, compiler/prototype/editor_text.hpp:11 (UTF-16 열)"


class Case(NamedTuple):
    id: str       # 실패 메시지에 나온다.
    pins: str     # 무엇을 고정하는가
    basis: str    # 근거 문서 절 또는 소스 위치
    source: bytes
    args: Tuple[str, ...]  # salus 인수. "$SRC"는 소스 파일 경로로 바뀌고, 없으면 소스를 표준 입력으로 준다.
    expect: Outcome


# ── 렉서 경계 ───────────────────────────────────────────────────────────────

# CR 단독 줄 끝과 그 줄의 // 주석. check는 CR을 공백으로 보고 주석을 LF까지 이어 읽는다(parse.cpp:438·443).
CR_COMMENT = b"module m;\r// note\rfn main() { io::println(1); }\r"
# 문자열 리터럴 안의 원시 바이트 0xFF. 렉서는 문자열 내용의 UTF-8을 검사하지 않는다(parse.cpp:523).
INVALID_STRING = b'module m;\nfn main() { io::println("a\xffb"); }\n'

LEXER_CASES = (
    Case("lex-crlf-line", "CRLF는 한 줄 끝이고 CR은 다음 줄의 열에 영향이 없다", COLUMNS,
         b"module m;\r\nfn main() { let x = ; }\r\n", ("check", "$SRC"),
         (1, b"", b"$SRC:2:21: [E_SYNTAX] expected an expression, found ';'\n")),
    Case("lex-cr-only-check", "결함 의심 2: check는 CR 단독을 줄 끝이 아닌 공백 한 열로 본다(2행이 아니라 1행 31열)",
         f"{LSP}, compiler/prototype/parse.cpp:438", b"module m;\rfn main() { let x = ; }\r", ("check", "$SRC"),
         (1, b"", b"$SRC:1:31: [E_SYNTAX] expected an expression, found ';'\n")),
    Case("lex-cr-comment-check", "결함 의심 2: CR 단독 파일의 // 주석이 LF까지 이어져 뒤의 fn main을 삼킨다",
         "compiler/prototype/parse.cpp:443", CR_COMMENT, ("check", "$SRC"),
         (1, b"", b"$SRC:1:49: [E_SYNTAX] expected at least one function declaration ('fn name() { ... }')\n")),
    Case("lex-cr-comment-fmt", "결함 의심 2: fmt도 check와 같은 렉서라서 같은 파일을 거부한다",
         "compiler/prototype/parse.cpp:443", CR_COMMENT, ("fmt", "$SRC"),
         (1, b"", b"$SRC:1:49: [E_SYNTAX] expected at least one function declaration ('fn name() { ... }')\n")),
    Case("lex-cr-comment-inspect", "결함 의심 2: inspect는 CR을 줄 경계로 정규화해 같은 파일에서 3행(0부터 2)의 main을 찾는다",
         f"{LSP}, compiler/prototype/navigation.cpp:252", CR_COMMENT, ("inspect", "$SRC"),
         (0, b'{"version":1,"testDiscovery":1,"symbols":[{"name":"main","detail":"fn main() -> void","kind":12,'
             b'"range":{"start":{"line":2,"character":0},"end":{"line":2,"character":29}},'
             b'"selectionRange":{"start":{"line":2,"character":3},"end":{"line":2,"character":7}}}],'
             b'"occurrences":[{"range":{"start":{"line":2,"character":3},"end":{"line":2,"character":7}},'
             b'"symbol":0,"declaration":true},'
             b'{"range":{"start":{"line":2,"character":24},"end":{"line":2,"character":25}},"detail":"f64"},'
             b'{"range":{"start":{"line":2,"character":16},"end":{"line":2,"character":23}},'
             b'"detail":"io::println -> void"}]}\n', b"")),
    Case("lex-cr-only-fmt", "fmt는 주석 없는 CR 단독 파일의 CR을 줄바꿈으로 세고 LF로 바꿔 쓴다(check와 다른 해석)",
         "compiler/prototype/format.cpp:26 (breaks), :38 (line_ending)", b"module m;\rfn main(){let a=1;\rlet b=2;}\r",
         ("fmt", "--stdin"),
         (0, b"module m;\n\nfn main() {\n    let a = 1;\n    let b = 2;\n}\n", b"")),
    Case("lex-tab-column", "탭은 한 열이다(탭 정지로 넓히지 않는다)", COLUMNS,
         b"module m;\nfn main() {\n\t\tlet x = ;\n}\n", ("check", "$SRC"),
         (1, b"", b"$SRC:3:11: [E_SYNTAX] expected an expression, found ';'\n")),
    Case("lex-scalar-columns", "주석의 한글·이모지와 문자열의 이모지는 각각 한 열이다(바이트 54열, UTF-16 46열이 아니라 44열)",
         COLUMNS, "module m;\nfn main() { /* 한글😀 */ let s = \"😀\"; let x = ; }\n".encode(), ("check", "$SRC"),
         (1, b"", b"$SRC:2:44: [E_SYNTAX] expected an expression, found ';'\n")),
    Case("lex-non-ascii-outside", "문자열·주석 밖의 비ASCII는 E_SYNTAX이고 복구는 UTF-8 시퀀스 전체를 한 열로 건너뛴다",
         f"{COLUMNS}, compiler/prototype/parse.cpp:266",
         "module m;\nfn main() { let a = é; let b = ; }\n".encode(), ("check", "--max-errors", "5", "$SRC"),
         (1, b"", b"$SRC:2:21: [E_SYNTAX] non-ASCII character outside a string literal or comment; only ASCII "
                  b"identifiers and operators are allowed\n"
                  b"$SRC:2:32: [E_SYNTAX] expected an expression, found ';'\n")),
    Case("lex-invalid-lead-byte", "잘못된 바이트 0xFF는 비ASCII 오류이고 한 열로 센다(다음 진단 32열)", COLUMNS,
         b"module m;\nfn main() { let a = \xff; let b = ; }\n", ("check", "--max-errors", "5", "$SRC"),
         (1, b"", b"$SRC:2:21: [E_SYNTAX] non-ASCII character outside a string literal or comment; only ASCII "
                  b"identifiers and operators are allowed\n"
                  b"$SRC:2:32: [E_SYNTAX] expected an expression, found ';'\n")),
    Case("lex-lone-continuation", "결함 의심(경미): 홀로 선 후속 바이트 0x80은 0열로 세어 같은 줄의 뒤 진단이 31열로 한 칸 당겨진다",
         f"{COLUMNS}, compiler/prototype/parse.cpp:428",
         b"module m;\nfn main() { let a = \x80; let b = ; }\n", ("check", "--max-errors", "5", "$SRC"),
         (1, b"", b"$SRC:2:21: [E_SYNTAX] non-ASCII character outside a string literal or comment; only ASCII "
                  b"identifiers and operators are allowed\n"
                  b"$SRC:2:31: [E_SYNTAX] expected an expression, found ';'\n")),
    Case("lex-invalid-utf8-comment", "주석 안의 잘못된 UTF-8은 검사하지 않고 받는다(소스 인코딩 규정이 문서에 없다)",
         "spec/grammar.ebnf:248 (COMMENT)", b"module m;\n// \xff\xfe\nfn main() { io::println(1); }\n",
         ("check", "$SRC"), (0, b"", b"")),
    Case("lex-invalid-utf8-string-check", "결함 의심 1: 문자열 리터럴 안의 0xFF를 check가 받는다(str은 UTF-8, STRING은 문자열)",
         "docs/02-syntax.md:98 (str은 UTF-8), spec/grammar.ebnf:243", INVALID_STRING, ("check", "$SRC"),
         (0, b"", b"")),
    Case("lex-invalid-utf8-string-run", "결함 의심 1: AST 실행이 UTF-8이 아닌 바이트를 그대로 출력한다",
         "docs/02-syntax.md:98", INVALID_STRING, ("run", "$SRC"), (0, b"a\xffb\n", b"")),
    Case("lex-invalid-utf8-string-mir", "결함 의심 1: MIR 실행도 같은 바이트를 출력한다",
         "docs/02-syntax.md:98", INVALID_STRING, ("run", "--engine", "mir", "$SRC"), (0, b"a\xffb\n", b"")),
    Case("lex-bom-start", "맨 앞 BOM은 받고 1행의 열에 넣지 않는다(module 뒤 ;는 8열)",
         f"{COLUMNS}, compiler/prototype/parse.cpp:245", b"\xef\xbb\xbfmodule ;\nfn main() {}\n", ("check", "$SRC"),
         (1, b"", b"$SRC:1:8: [E_SYNTAX] expected module name, found ';'\n")),
    Case("lex-bom-middle", "맨 앞이 아닌 BOM은 문자열 밖의 비ASCII 문자로 거부한다",
         "compiler/prototype/parse.cpp:245 (맨 앞 BOM만 허용), compiler/prototype/parse.cpp:352 (그 밖의 비ASCII 거부)", b"module m;\n\xef\xbb\xbffn main() {}\n", ("check", "$SRC"),
         (1, b"", b"$SRC:2:1: [E_SYNTAX] non-ASCII character outside a string literal or comment; only ASCII "
                  b"identifiers and operators are allowed\n")),
)


# ── fmt 서식 ────────────────────────────────────────────────────────────────

class FmtCase(NamedTuple):
    id: str
    pins: str
    basis: str
    source: bytes
    options: Tuple[str, ...]  # 들여쓰기 옵션. 입력은 표준 입력으로 준다.
    formatted: bytes          # 종료 코드 0, 빈 stderr와 함께 나와야 하는 stdout 전체


FMT_CASES = (
    FmtCase("fmt-function-module-imports", "module·import는 한 줄씩, 선언 사이는 빈 줄 하나, 매개변수·화살표·이항 연산자 주위 공백",
            FMT, b"module m;import std.io;fn add(a:i32,b:i32)->i32{a+b}export fn main(){let x:i32=add(1,2);io::println(x);}",
            (),
            b"module m;\nimport std.io;\n\n"
            b"fn add(a: i32, b: i32) -> i32 {\n    a + b\n}\n\n"
            b"export fn main() {\n    let x: i32 = add(1, 2);\n    io::println(x);\n}\n"),
    FmtCase("fmt-struct-destructor", "구조체 필드는 한 줄씩, export 필드와 소멸자 본문은 한 단계 더 들여 쓴다", FMT,
            b"module m;struct Dose{mg:f64[mg];export count:i32;}export struct Pair{a:i32;b:i32;~Pair(){io::println(1);}}"
            b"fn main(){}",
            (),
            b"module m;\n\nstruct Dose {\n    mg: f64[mg];\n    export count: i32;\n}\n\n"
            b"export struct Pair {\n    a: i32;\n    b: i32;\n    ~Pair() {\n        io::println(1);\n    }\n}\n\n"
            b"fn main() {}\n"),
    FmtCase("fmt-enum", "열거형 변형은 한 줄씩이고 레코드 변형의 필드는 한 줄 안에 둔다", FMT,
            b'module m;enum Event{Idle,Retry(i32),Done{code:i32,note:str}}export enum E{A}'
            b'fn main(){let e=Event::Done{code:1,note:"x"};}',
            (),
            b"module m;\n\nenum Event {\n    Idle,\n    Retry(i32),\n    Done { code: i32, note: str }\n}\n\n"
            b"export enum E {\n    A\n}\n\n"
            b'fn main() {\n    let e = Event::Done { code: 1, note: "x" };\n}\n'),
    FmtCase("fmt-match", "match 갈래는 한 줄씩이고 | 대안·범위 패턴·가드 주위 공백을 정리한다(..=는 붙인다)", FMT,
            b'module m;fn classify(n:i32)->str{match n{0=>"zero",1|2=>"few",3..=9 if n>4=>"some",_=>"many"}}fn main(){}',
            (),
            b"module m;\n\nfn classify(n: i32) -> str {\n    match n {\n"
            b'        0 => "zero",\n        1 | 2 => "few",\n        3..=9 if n > 4 => "some",\n        _ => "many"\n'
            b"    }\n}\n\nfn main() {}\n"),
    FmtCase("fmt-contracts", "pre·post 계약은 서명 줄에 남기고 post 바인더 뒤 공백, 단위 표기 안은 붙여 쓴다", FMT,
            b"module m;fn rate(dose:f64[mg],hours:f64[h])->f64[mg/h] pre(hours>0[h]) post(r:r>=0[mg/h]){dose/hours}"
            b"fn main(){}",
            (),
            b"module m;\n\n"
            b"fn rate(dose: f64[mg], hours: f64[h]) -> f64[mg/h] pre(hours > 0[h]) post(r: r >= 0[mg/h]) {\n"
            b"    dose / hours\n}\n\nfn main() {}\n"),
    FmtCase("fmt-comment-placement", "선언 앞 주석은 선언과 함께 옮기고, 줄 끝·블록 주석은 앞 문장에 붙이며, 빈 줄로 떨어진 주석은 그 빈 줄을 유지한다",
            FMT,
            b"module m;\n// lead for a\nfn a(){let x=1; // after x\nlet y=2;/* mid */let z=3;}\n\n\n// lead for main\n\n"
            b"fn main(){}\n",
            (),
            b"module m;\n\n// lead for a\nfn a() {\n    let x = 1; // after x\n    let y = 2; /* mid */\n"
            b"    let z = 3;\n}\n\n// lead for main\n\nfn main() {}\n"),
    FmtCase("fmt-blank-lines", "연속한 빈 줄은 하나로 줄이고 블록 처음·끝의 빈 줄 하나는 유지하며 파일 끝 빈 줄은 없앤다",
            FMT,
            b"module m;\n\n\n\nfn a() {}\nfn b(){\n\n\nlet x=1;\n\n\n\nlet y=2;\n\n\n}\n\n\n\nfn main(){}\n\n\n",
            (),
            b"module m;\n\nfn a() {}\n\nfn b() {\n\n    let x = 1;\n\n    let y = 2;\n\n}\n\nfn main() {}\n"),
    FmtCase("fmt-long-line", "긴 줄은 다시 감싸지 않는다(줄 길이 한도 없음)", FMT,
            b"module m;fn main(){let total=first_value_with_a_long_name+second_value_with_a_long_name"
            b"+third_value_with_a_long_name+fourth;}",
            (),
            b"module m;\n\nfn main() {\n    let total = first_value_with_a_long_name + second_value_with_a_long_name"
            b" + third_value_with_a_long_name + fourth;\n}\n"),
    FmtCase("fmt-user-line-breaks", "괄호·대괄호 안에서 사용자가 넣은 줄바꿈은 유지하고 이어지는 줄을 한 단계 들여 쓴다", FMT,
            b"module m;fn main(){let total=add(first,\nsecond,\nthird);let a=[1,\n2];}",
            (),
            b"module m;\n\nfn main() {\n    let total = add(first,\n        second,\n        third);\n"
            b"    let a = [1,\n        2];\n}\n"),
    FmtCase("fmt-if-else", "중첩 if와 else if·else 블록을 단계마다 들여 쓰고 } else {로 잇는다", FMT,
            b"module m;fn f(n:i32)->i32{if n>0{if n>9{2}else{1}}else if n==0{0}else{-1}}fn main(){}",
            (),
            b"module m;\n\nfn f(n: i32) -> i32 {\n    if n > 0 {\n        if n > 9 {\n            2\n        } else {\n"
            b"            1\n        }\n    } else if n == 0 {\n        0\n    } else {\n        -1\n    }\n}\n\n"
            b"fn main() {}\n"),
    FmtCase("fmt-attributes", "추적·시험 속성은 한 줄에 하나씩 선언 위에 두고 인수 주위 공백을 정리한다", FMT,
            b'module m;#[req("SRS-1")]#[risk_control("RC-1",hazard="HAZ-1")]fn dose()->i32{1}'
            b'#[test]#[verifies("SRS-1")]fn checks_dose(){assert(dose()==1);}fn main(){}',
            (),
            b'module m;\n\n#[req("SRS-1")]\n#[risk_control("RC-1", hazard = "HAZ-1")]\nfn dose() -> i32 {\n    1\n}\n\n'
            b'#[test]\n#[verifies("SRS-1")]\nfn checks_dose() {\n    assert(dose() == 1);\n}\n\nfn main() {}\n'),
    FmtCase("fmt-async-scope", "async 클로저 |s| 뒤 공백, 클로저 블록 들여쓰기, }).await 붙여 쓰기", FMT,
            b"module m;async fn work(n:i32)->i32{n}async fn main(){task::scope(async |s|{let a=s.spawn(work(1));"
            b"let b=a.await;}).await;}",
            (),
            b"module m;\n\nasync fn work(n: i32) -> i32 {\n    n\n}\n\nasync fn main() {\n    task::scope(async |s| {\n"
            b"        let a = s.spawn(work(1));\n        let b = a.await;\n    }).await;\n}\n"),
    FmtCase("fmt-fstring-units-generics", "보간 문자열 안의 공백·{{}}, 단위 표기, 중첩 제네릭 >>는 원문 그대로 둔다", FMT,
            b'module m;fn main(){let n=3;let mg=2.5[mg/h];let c:Channel<Channel<i32>>=channel::new(1);'
            b'io::println(f"n={ n+1 }  {{x}} {mg}");}',
            (),
            b"module m;\n\nfn main() {\n    let n = 3;\n    let mg = 2.5[mg/h];\n"
            b"    let c: Channel<Channel<i32>> = channel::new(1);\n"
            b'    io::println(f"n={ n+1 }  {{x}} {mg}");\n}\n'),
    FmtCase("fmt-let-else-if-let", "let … else 블록과 if let, as 단위 환산의 공백", FMT,
            b"module m;enum R{Ok(i32),Err}fn main(){let R::Ok(v)=R::Ok(1) else{return;};"
            b"if let R::Ok(w)=R::Err{io::println(w);}let g=1.5[mg] as f64[ug];}",
            (),
            b"module m;\n\nenum R {\n    Ok(i32),\n    Err\n}\n\nfn main() {\n    let R::Ok(v) = R::Ok(1) else {\n"
            b"        return;\n    };\n    if let R::Ok(w) = R::Err {\n        io::println(w);\n    }\n"
            b"    let g = 1.5[mg] as f64[ug];\n}\n"),
    FmtCase("fmt-operators", "단항 연산자는 붙이고 이항·복합 대입 연산자 주위에는 공백, 범위 연산자는 붙인다", FMT,
            b"module m;fn main(){let a=!b&&c||d;let e=-f*(g+h)/i;var j=0;j-=1;let k=a==b;let r=0..10;let q=0..=n;"
            b"let t=x as i32;}",
            (),
            b"module m;\n\nfn main() {\n    let a = !b && c || d;\n    let e = -f * (g + h) / i;\n    var j = 0;\n"
            b"    j -= 1;\n    let k = a == b;\n    let r = 0..10;\n    let q = 0..=n;\n    let t = x as i32;\n}\n"),
    FmtCase("fmt-indent-width-2", "--indent-width 2는 단계마다 공백 두 칸이다(for·while·break·+=)", FMT,
            b"module m;fn main(){let a=[1,2,3];for x in a{if x>1{break;}}var i=0;while i<3{i+=1;}}",
            ("--indent-width", "2"),
            b"module m;\n\nfn main() {\n  let a = [1, 2, 3];\n  for x in a {\n    if x > 1 {\n      break;\n    }\n  }\n"
            b"  var i = 0;\n  while i < 3 {\n    i += 1;\n  }\n}\n"),
    FmtCase("fmt-use-tabs", "--use-tabs는 단계마다 탭 하나다", FMT,
            b"module m;fn main(){for x in [1,2]{if x>1{continue;}}}",
            ("--use-tabs",),
            b"module m;\n\nfn main() {\n\tfor x in [1, 2] {\n\t\tif x > 1 {\n\t\t\tcontinue;\n\t\t}\n\t}\n}\n"),
    FmtCase("fmt-crlf", "CRLF 파일은 새로 넣는 줄바꿈까지 CRLF로 쓰고 줄 끝 주석 뒤 CR을 겹쳐 쓰지 않는다", FMT,
            b"module m;\r\nfn main(){let a=1; // note\r\nlet b=2;}\r\n",
            (),
            b"module m;\r\n\r\nfn main() {\r\n    let a = 1; // note\r\n    let b = 2;\r\n}\r\n"),
    FmtCase("fmt-mixed-endings", "줄 끝이 섞이면 첫 줄 끝(LF)의 형식으로 통일한다", FMT,
            b"module m;\nfn main(){let a=1;\r\nlet b=2;}\r\n",
            (),
            b"module m;\n\nfn main() {\n    let a = 1;\n    let b = 2;\n}\n"),
    FmtCase("fmt-bom", "맨 앞 BOM을 보존한다", FMT, b"\xef\xbb\xbfmodule m;fn main(){}", (),
            b"\xef\xbb\xbfmodule m;\n\nfn main() {}\n"),
)

FMT_ERROR_CASES = (
    Case("fmt-syntax-error", "구문 오류는 출력 없이 1과 <stdin> 위치의 진단이다", FMT,
         b"module m;fn main(){let x=;}", ("fmt", "--stdin"),
         (1, b"", b"<stdin>:1:26: [E_SYNTAX] expected an expression, found ';'\n")),
    Case("fmt-editor-syntax-error", "--editor도 구문 오류에서는 JSON 없이 같은 진단이다", f"{FMT}, {EDITOR_JSON}",
         b"module m;fn main(){let x=;}", ("fmt", "--editor", "--stdin"),
         (1, b"", b"<stdin>:1:26: [E_SYNTAX] expected an expression, found ';'\n")),
)

# ── fmt --editor JSON ───────────────────────────────────────────────────────

EDITOR_CASES = (
    Case("editor-escapes", "결과 전체를 text 문자열 하나로 내며 LF는 \\u000a, 따옴표·역슬래시는 \\로 쓰고 한글·이모지는 그대로 둔다",
         EDITOR_JSON, 'module m;\n// 주석 "q" \\ 끝😀\nfn main(){io::println("a\\tb\\"c");}'.encode(),
         ("fmt", "--editor", "--stdin"),
         (0, '{"salusFormat":1,"text":"module m;\\u000a\\u000a// 주석 \\"q\\" \\\\ 끝😀\\u000a'
             'fn main() {\\u000a    io::println(\\"a\\\\tb\\\\\\"c\\");\\u000a}\\u000a"}\n'.encode(), b"")),
    Case("editor-tabs", "--editor와 --use-tabs를 함께 쓰면 탭은 \\u0009다", EDITOR_JSON,
         b"module m;fn main(){let a=1;}", ("fmt", "--editor", "--use-tabs", "--stdin"),
         (0, b'{"salusFormat":1,"text":"module m;\\u000a\\u000afn main() {\\u000a\\u0009let a = 1;\\u000a}\\u000a"}\n', b"")),
    Case("editor-crlf", "CRLF는 \\u000d\\u000a로 쓴다", EDITOR_JSON, b"module m;\r\nfn main(){}\r\n",
         ("fmt", "--editor", "--stdin"),
         (0, b'{"salusFormat":1,"text":"module m;\\u000d\\u000a\\u000d\\u000afn main() {}\\u000d\\u000a"}\n', b"")),
    Case("editor-control-bytes", "문자열 안의 원시 제어 문자와 DEL은 \\u00XX로 쓴다", EDITOR_JSON,
         b'module m;fn main(){let s="\x01\x7f";}', ("fmt", "--editor", "--stdin"),
         (0, b'{"salusFormat":1,"text":"module m;\\u000a\\u000afn main() {\\u000a    let s = \\"\\u0001\\u007f\\";'
             b'\\u000a}\\u000a"}\n', b"")),
    Case("editor-line-separator", "문자열 안의 U+2028은 이스케이프하지 않고 원래 바이트로 둔다(적중 줄·감사 줄과 다른 규칙)",
         f"{EDITOR_JSON}, compiler/prototype/trace_hit.hpp:58", 'module m;fn main(){let s="a\u2028b";}'.encode(),
         ("fmt", "--editor", "--stdin"),
         (0, '{"salusFormat":1,"text":"module m;\\u000a\\u000afn main() {\\u000a    let s = \\"a\u2028b\\";'
             '\\u000a}\\u000a"}\n'.encode(), b"")),
    Case("editor-invalid-utf8", "결함 의심 1: 문자열 리터럴의 0xFF가 JSON에 그대로 들어가 stdout이 UTF-8 JSON이 아니다",
         f"{EDITOR_JSON}, RFC 8259 8.1 (JSON 텍스트는 UTF-8)", INVALID_STRING, ("fmt", "--editor", "--stdin"),
         (0, b'{"salusFormat":1,"text":"module m;\\u000a\\u000afn main() {\\u000a    io::println(\\"a\xffb\\");'
             b'\\u000a}\\u000a"}\n', b"")),
)

# ── inspect JSON ────────────────────────────────────────────────────────────


class InspectCase(NamedTuple):
    id: str
    pins: str
    basis: str
    source: bytes
    json: bytes  # inspect FILE과 inspect --stdin이 종료 코드 0, 빈 stderr와 함께 내야 하는 stdout 전체


INSPECT_CASES = (
    InspectCase(
        "inspect-utf16-ranges",
        "범위의 character는 UTF-16 단위다: 주석의 😀(2단위) 뒤 fn은 11, 문자열의 😀 뒤 d는 57이고 end는 포함하지 않는다",
        f"{INSPECT}, {LSP}",
        'module nav;\nstruct Dose { mg: f64[mg]; }\n/* 용량😀 */ fn total(d: Dose) -> f64[mg] { let s = "한😀"; d.mg }\n'
        .encode(),
        b'{"version":1,"testDiscovery":1,"symbols":['
        b'{"name":"Dose","detail":"struct Dose","kind":23,'
        b'"range":{"start":{"line":1,"character":0},"end":{"line":1,"character":28}},'
        b'"selectionRange":{"start":{"line":1,"character":7},"end":{"line":1,"character":11}}},'
        b'{"name":"mg","detail":"mg: f64[mg]","kind":8,'
        b'"range":{"start":{"line":1,"character":14},"end":{"line":1,"character":26}},'
        b'"selectionRange":{"start":{"line":1,"character":14},"end":{"line":1,"character":16}},"parent":0},'
        b'{"name":"total","detail":"fn total(d: Dose) -> f64[mg]","kind":12,'
        b'"range":{"start":{"line":2,"character":11},"end":{"line":2,"character":63}},'
        b'"selectionRange":{"start":{"line":2,"character":14},"end":{"line":2,"character":19}}},'
        b'{"name":"d","detail":"d: Dose","kind":13,'
        b'"range":{"start":{"line":2,"character":20},"end":{"line":2,"character":21}},'
        b'"selectionRange":{"start":{"line":2,"character":20},"end":{"line":2,"character":21}},"parent":2},'
        b'{"name":"s","detail":"let s: str","kind":13,'
        b'"range":{"start":{"line":2,"character":46},"end":{"line":2,"character":47}},'
        b'"selectionRange":{"start":{"line":2,"character":46},"end":{"line":2,"character":47}},"parent":2}],'
        b'"occurrences":['
        b'{"range":{"start":{"line":1,"character":7},"end":{"line":1,"character":11}},"symbol":0,"declaration":true},'
        b'{"range":{"start":{"line":1,"character":14},"end":{"line":1,"character":16}},"symbol":1,"declaration":true},'
        b'{"range":{"start":{"line":2,"character":14},"end":{"line":2,"character":19}},"symbol":2,"declaration":true},'
        b'{"range":{"start":{"line":2,"character":23},"end":{"line":2,"character":27}},"symbol":0},'
        b'{"range":{"start":{"line":2,"character":20},"end":{"line":2,"character":21}},"symbol":3,"declaration":true},'
        b'{"range":{"start":{"line":2,"character":46},"end":{"line":2,"character":47}},"symbol":4,"declaration":true},'
        b'{"range":{"start":{"line":2,"character":57},"end":{"line":2,"character":58}},"symbol":3},'
        b'{"range":{"start":{"line":2,"character":59},"end":{"line":2,"character":61}},"symbol":1}]}\n'),
    InspectCase(
        "inspect-bom-first-line",
        "맨 앞 BOM은 1행(0번 줄)에서만 UTF-16 한 단위로 센다(fn은 12가 아니라 13). 선언 출현이 본문 출현보다 먼저 온다",
        f"{INSPECT}, compiler/prototype/navigation.cpp:269",
        "\ufeffmodule nav; fn one() -> i32 { 1 }\nfn two() -> i32 { 2 }\n".encode(),
        b'{"version":1,"testDiscovery":1,"symbols":['
        b'{"name":"one","detail":"fn one() -> i32","kind":12,'
        b'"range":{"start":{"line":0,"character":13},"end":{"line":0,"character":34}},'
        b'"selectionRange":{"start":{"line":0,"character":16},"end":{"line":0,"character":19}}},'
        b'{"name":"two","detail":"fn two() -> i32","kind":12,'
        b'"range":{"start":{"line":1,"character":0},"end":{"line":1,"character":21}},'
        b'"selectionRange":{"start":{"line":1,"character":3},"end":{"line":1,"character":6}}}],'
        b'"occurrences":['
        b'{"range":{"start":{"line":0,"character":16},"end":{"line":0,"character":19}},"symbol":0,"declaration":true},'
        b'{"range":{"start":{"line":1,"character":3},"end":{"line":1,"character":6}},"symbol":1,"declaration":true},'
        b'{"range":{"start":{"line":0,"character":31},"end":{"line":0,"character":32}},"detail":"i32"},'
        b'{"range":{"start":{"line":1,"character":18},"end":{"line":1,"character":19}},"detail":"i32"}]}\n'),
)


# ── 표 등록부 ───────────────────────────────────────────────────────────────
# 시험 메서드 이름 → 그 메서드가 실행하는 사례 표.
#   test_case_tables_are_registered  모듈의 사례 표는 모두 정확히 한 번 여기에 있고, 여기의 이름은 모두 unittest가 수집하는
#                                    시험 메서드다(새 TestLoader의 getTestCaseNames. -k 실행 필터를 받지 않는다).
#   row·exact·tearDown               실행 시점에 센다. 행마다 정해진 수만큼 정확 대조를 했는지 그 행의 끝에서 보고, 시험
#                                    메서드가 끝나면 등록한 표의 행이 모두 차례대로 대조됐는지 본다.
SUITES = {
    "test_lexer_boundaries": (LEXER_CASES,),
    "test_fmt_errors": (FMT_ERROR_CASES,),
    "test_fmt_editor_json": (EDITOR_CASES,),
    "test_fmt_components_are_exact_and_idempotent": (FMT_CASES,),
    "test_inspect_json": (INSPECT_CASES,),
}


def case_tables():
    """모듈 전역의 사례 표(비어 있지 않고 원소가 모두 Case·FmtCase·InspectCase인 튜플)를 이름과 함께 돌려준다."""
    return {name: value for name, value in globals().items()
            if isinstance(value, tuple) and value and all(isinstance(item, (Case, FmtCase, InspectCase)) for item in value)}


class FrontendGolden(unittest.TestCase):
    maxDiff = None

    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="salus golden ")
        self.addCleanup(scratch.cleanup)
        self.dir = Path(scratch.name)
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
        """컴파일러 출력의 정확 대조다. row가 행마다 횟수를 센다."""
        self.assertEqual(got, want, msg)
        self.compared += 1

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
        ids = [case.id for table in registered for case in table]
        self.assertEqual(sorted(ids), sorted(set(ids)), "사례 id가 겹친다")

    def call(self, args, stdin=b""):
        r = subprocess.run([str(BINARY), *map(str, args)], input=stdin, capture_output=True, timeout=30)
        return r.returncode, r.stdout, r.stderr

    def outcome(self, case):
        src = self.dir / f"{case.id}.sal"
        src.write_bytes(case.source)
        args = [a.replace("$SRC", str(src)) for a in case.args]
        got = self.call(args, b"" if "$SRC" in case.args else case.source)
        want = tuple(v.replace(b"$SRC", str(src).encode()) if isinstance(v, bytes) else v for v in case.expect)
        return got, want

    def run_cases(self):
        """등록부가 이 시험 메서드에 준 표를 모두 실행한다. 행마다 정확 대조 한 번이다."""
        for case in (case for table in SUITES[self._testMethodName] for case in table):
            with self.row(case, 1):
                got, want = self.outcome(case)
                self.exact(got, want)

    def test_lexer_boundaries(self):
        self.run_cases()

    def test_fmt_errors(self):
        self.run_cases()

    def test_fmt_editor_json(self):
        self.run_cases()

    def test_fmt_components_are_exact_and_idempotent(self):
        for case in FMT_CASES:
            with self.row(case, 4):  # --stdin, 두 번째 적용, --check 두 번
                self.exact(self.call(["fmt", *case.options, "--stdin"], case.source), (0, case.formatted, b""))
                # 멱등: 결과에 다시 적용해도 같은 바이트다.
                self.exact(self.call(["fmt", *case.options, "--stdin"], case.formatted),
                           (0, case.formatted, b""), "두 번째 적용")
                src = self.dir / f"{case.id}.sal"
                src.write_bytes(case.formatted)
                self.exact(self.call(["fmt", "--check", *case.options, src]), (0, b"", b""), "--check 결과")
                src.write_bytes(case.source)
                changed = 1 if case.source != case.formatted else 0
                self.exact(self.call(["fmt", "--check", *case.options, src]), (changed, b"", b""), "--check 입력")
                self.assertEqual(src.read_bytes(), case.source, "--check는 파일을 바꾸지 않는다")

    def test_inspect_json(self):
        for case in INSPECT_CASES:
            with self.row(case, 2):
                src = self.dir / f"{case.id}.sal"
                src.write_bytes(case.source)
                self.exact(self.call(["inspect", src]), (0, case.json, b""), "inspect FILE")
                self.exact(self.call(["inspect", "--stdin"], case.source), (0, case.json, b""), "inspect --stdin")


if __name__ == "__main__":
    # 첫 인수가 있는 파일이면 컴파일러 경로다. 그 밖의 인수(시험 이름·-k 등)는 unittest에 그대로 넘긴다. 첫 인수가 옵션이
    # 아니고 경로 구분자가 들었는데 파일이 아니면 시험 이름으로 넘기지 않고(unittest의 AttributeError 대신) 이유를 말하고 멈춘다.
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        BINARY = Path(sys.argv.pop(1)).resolve()
    elif len(sys.argv) > 1 and not sys.argv[1].startswith("-") and "/" in sys.argv[1]:
        sys.exit(f"컴파일러 실행 파일이 아니다(없거나 디렉터리다): {sys.argv[1]}")
    unittest.main(verbosity=2)
