"""salus 명령줄 계약: 인수 처리, 종료 코드와 출력 형식을 사례 표로 고정한다.

사례 하나는 salus 인수(argv), 표준 입력(stdin), 작업 디렉터리에 둘 파일(files), 정확한 종료 코드·stdout·stderr다.
언어 진단(E_SYNTAX·E_TYPE 등)과 fmt 서식·inspect JSON은 다른 시험 파일이 맡는다. 여기서는 그 진단이 어느
스트림에 어떤 종료 코드로 나오는지만 본다.

자리표시자(기대값·인수·환경 변수의 원문에서 한 번에 치환한다. 넣은 값 안의 같은 글자는 다시 바꾸지 않는다)
  $DIR    사례 작업 디렉터리의 실제 경로(심볼릭 링크를 푼 경로). 프로젝트 파일은 경로를 절대 경로로 바꾼다.
          텍스트 진단·인수·환경 변수에서는 경로 원문 그대로 쓴다.
  $JSON_DIR  JSON 문자열 값 안의 $DIR. salus의 JSON 규칙(json_text)대로 큰따옴표·역슬래시·제어 문자를 이스케이프한다.
  $USAGE  tests/prototype/golden/usage.txt의 사용법 본문. main.cpp의 사용법 오류는 "salus: 문제\n" 다음에 이 본문을 쓴다.
  $C1 $C2 $C3  영향 분석 사례에서 만든 Git 커밋 ID(실행마다 시각이 달라 ID가 바뀐다).

단독 실행: python3 -IB tests/prototype/test_cli_contract.py [컴파일러 경로]
"""
import contextlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from typing import NamedTuple, Optional, Tuple

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"
USAGE = (Path(__file__).resolve().parent / "golden/usage.txt").read_text(encoding="utf-8")
MAIN = "compiler/prototype/main.cpp"
TEST_CPP = "compiler/prototype/cli_test.cpp"
TRACE_CPP = "compiler/prototype/cli_trace.cpp"

# 표준 입력을 디렉터리로 연다. 읽기 자체가 실패하는 입력이다(EISDIR).
STDIN_IS_DIRECTORY = "<stdin is a directory>"


class Cli(NamedTuple):
    id: str                         # 실패 메시지에 나오는 사례 이름
    pins: str                       # 무엇을 고정하는가
    basis: str                      # 근거 문서 절 또는 소스 행
    argv: Tuple[str, ...]           # salus 뒤의 인수
    status: int                     # 기대 종료 코드
    stdout: str                     # 기대 표준 출력 전체
    stderr: str                     # 기대 표준 오류 전체
    files: Tuple[str, ...] = ()     # FIXTURES에서 작업 디렉터리로 복사할 파일
    stdin: str = ""                 # 표준 입력 바이트(UTF-8) 또는 STDIN_IS_DIRECTORY
    prepare: Tuple[Tuple[str, ...], ...] = ()  # 사례 전에 실행해 0으로 끝나야 하는 salus 인수
    env: Tuple[Tuple[str, str], ...] = ()      # 추가 환경 변수($DIR 치환)


def usage(problem):
    """사용법 오류의 표준 오류 전체다."""
    return "salus: " + problem + "\n$USAGE"


def subcommand_usage(problem):
    """cli_sub::usage_error는 전체 사용법 대신 도움말 명령을 안내한다."""
    return "salus: " + problem + "\nuse 'salus --help' for usage\n"


# ----- 작업 디렉터리에 두는 입력 파일 ------------------------------------------------------------

APP = '''module app;

fn main() {
    io::println("hi");
}
'''
# 자식 하나를 띄운다. 스케줄 선택이 세 번 나오고 결과는 모두 같다.
ONE_CHILD = '''module two;

async fn child() {}

async fn main() {
    task::scope(async |s| {
        s.spawn(child());
    }).await;
}
'''
# 쓰기와 읽기의 순서에 따라 main이 0 또는 1을 돌려준다. 기본 한계 안에 모든 순서를 다 보지 못한다.
RACE = '''module race;

async fn write(cell: AtomicI32) {
    cell.store(1);
}

async fn read(cell: AtomicI32, result: Channel<i32>) {
    result.send(cell.load()).await;
}

async fn main() -> i32 {
    let cell = AtomicI32::new(0);
    let result = channel::bounded(1);
    task::scope(async |s| {
        s.spawn(write(cell));
        s.spawn(read(cell, result));
    }).await;
    result.recv().await
}
'''
# 기본 순서에서는 부모의 쓰기가 먼저라 통과하고, 자식이 먼저 읽는 순서에서만 5:5의 단언이 실패한다.
FLAKY = '''module flaky;

async fn check(cell: AtomicI32) {
    let seen = cell.load();
    assert(seen == 1);
}

async fn main() {
    let cell = AtomicI32::new(0);
    task::scope(async |s| {
        s.spawn(check(cell));
        cell.store(1);
    }).await;
}
'''
OK = '''module ok;

#[req("REQ-ONE")]
fn one() -> i32 {
    1
}

fn main() {
    io::println(one());
}

#[test]
#[verifies("REQ-ONE")]
fn checks_one() {
    assert(one() == 1);
}
'''
# 통과(10행), 단언 실패(15행, 단언은 16:5), 0이 아닌 i32 반환(20행)이 한 개씩이다.
SUITE = '''module suite;

#[req("REQ-HALF")]
fn half(n: i32) -> i32 {
    n / 2
}

#[test]
#[verifies("REQ-HALF")]
fn halves_even() {
    assert(half(4) == 2);
}

#[test]
fn halves_odd() {
    assert(half(3) == 2);
}

#[test]
fn returns_code() -> i32 {
    half(2)
}
'''
# 추적 오류를 한 파일에 모았다. open은 #[req] 없이 공개하고, REQ-K는 요구사항과 위험 통제에 함께 붙고,
# RC-H는 위해가 서로 다르며, REQ-ORPHAN은 검증 테스트만 있다.
LINKS = '''module links;

export fn open() -> i32 {
    1
}

#[req("REQ-K")]
fn as_req() {}

#[risk_control("REQ-K", hazard = "HZ-A")]
fn as_control() {}

#[risk_control("RC-H", hazard = "HZ-A")]
fn first() {}

#[risk_control("RC-H", hazard = "HZ-B")]
fn second() {}

#[test]
#[verifies("REQ-ORPHAN")]
fn orphan() {}
'''
# 같은 출력·감사를 AST·MIR은 그대로, 네이티브 링크 단계(relink)는 바꿔 낸다.
DIFF = '''module diff;

#[test]
fn prints() {
    io::println("ALPHA");
}

#[test]
fn audits() {
    trace::audit("AUDIT-A");
}

#[test]
fn same() {
    assert(true);
}
'''
def caller_tool(value):
    """시험을 시작한 환경이 고른 도구 경로를, 사례마다 작업 디렉터리를 바꾼 뒤에도 같은 파일을 가리키게 한다.

    salus는 이 값을 posix_spawnp로 실행한다(compiler/prototype/native_build.cpp:85). 경로 구분자가 든 상대 경로는
    실행 시점의 작업 디렉터리(사례 디렉터리) 기준이 되므로, 시험을 시작한 디렉터리 기준 절대 경로로 바꾼다. 경로 정규화는
    하지 않는다(심볼릭 링크 아래의 `..`가 뜻을 바꾸지 않게 한다). 구분자가 없는 이름은 바꾸지 않고 PATH에서 찾게 둔다."""
    separators = {os.sep, os.altsep} - {None}
    return os.path.join(os.getcwd(), value) if any(s in value for s in separators) else value


# 링크 직전의 LLVM IR에서 문자열 두 개를 바꾼 뒤 실제 드라이버를 부른다. 네이티브 관측만 달라진다.
# 사례가 SALUS_CLANGXX를 이 래퍼로 바꾸기 전에, 시험을 시작한 환경이 고른 드라이버를 보존해 래퍼에 적어 둔다.
# 고르는 규칙은 salus(compiler/prototype/native_build.cpp:74)와 같다. 비어 있지 않은 SALUS_CLANGXX, 없으면 PATH의 clang++.
# 래퍼는 사례 디렉터리에서 실행되므로 상대 경로는 caller_tool이 미리 절대 경로로 바꾼다.
LINK_DRIVER = caller_tool(os.environ.get("SALUS_CLANGXX") or "clang++")
RELINK = ("#!" + sys.executable + " -I\nimport os, sys\n"
          "ll = next(a for a in sys.argv if a.endswith('.ll'))\n"
          "data = open(ll, 'rb').read().replace(b'ALPHA', b'OMEGA').replace(b'AUDIT-A', b'AUDIT-B')\n"
          "open(ll, 'wb').write(data)\n"
          f"driver = {LINK_DRIVER!r}\n"
          "os.execvp(driver, [driver, *sys.argv[1:]])\n")
CALC = '''module calc;

fn twice(n: i32) -> i32 {
    n * 2
}
'''
BAD = '''module bad;

fn main() {
    absent();
}
'''
DUP_TEST_ID = '''module dup_test_id;

#[req("R1")]
fn f() {}

#[test("UT-1")]
#[verifies("R1")]
fn a() {}

#[test("UT-1")]
#[verifies("R1")]
fn b() {}
'''
EV_BAD = "{bad json\n"
EV_UNKNOWN = ('{"salusEvidence":1,"suite":"smoke","results":[{"test_id":"E2E-1","function":"f1",'
              '"verifies":["REQ-UNKNOWN"],"status":"passed"}]}\n')
EV_FAILED = ('{"salusEvidence":1,"suite":"smoke","results":[{"test_id":"E2E-2","function":"f2",'
             '"verifies":["REQ-ONE"],"status":"failed"}]}\n')
NO_ID = "module empty;\n\nfn main() {}\n"
E2 = "// engines: mir, native\nmodule t;\n#[test]\nfn only() { assert(true); }\n"

FIXTURES = {
    "app.sal": APP, "one_child.sal": ONE_CHILD, "race.sal": RACE, "flaky.sal": FLAKY, "ok.sal": OK, "suite.sal": SUITE,
    "e2.sal": E2, "mix/ok.sal": OK, "mix/e2.sal": E2,
    "links.sal": LINKS, "diff.sal": DIFF, "relink": RELINK, "fail-cc": "#!/bin/sh\nexit 1\n",
    "calc.sal": CALC, "bad.sal": BAD, "dup_test_id.sal": DUP_TEST_ID, "ev-bad.json": EV_BAD,
    "ev-unknown.json": EV_UNKNOWN, "ev-failed.json": EV_FAILED,
    "empty.sal": NO_ID, "sub/inner.sal": OK.replace("module ok;", "module inner;"),
    "in.txt": "line\n", "ids.txt": "REQ-ONE\nREQ-MISSING\n", "bad-ids.txt": "REQ-ONE\nnot an id\n",
    "one-id.txt": "REQ-ONE\n", "more.txt": "REQ-ONE\nREQ-TWO\n",
    "app.salproj": 'entry "app.sal";\n',
    "good.salproj": 'entry "ok.sal";\nrequirements "one-id.txt";\n',
    "bare.salproj": 'entry "ok.sal";\n',
    "typo.salproj": 'entry "ok.sal";\nchekcs "x";\n',
    "missids.salproj": 'entry "ok.sal";\nrequirements "more.txt";\n',
    "badsrc.salproj": 'entry "bad.sal";\n',
    "ghost.salproj": 'entry "ghost.sal";\n',
    "untested.salproj": 'entry "empty.sal";\n',
    "proj/p.salproj": 'entry "main.sal";\nchecks "checks";\n', "proj/main.sal": NO_ID,
    "proj/checks/c.sal": OK.replace("module ok;", "module c;"),
}
EXECUTABLE = {"relink", "fail-cc"}

A = ("app.sal",)


# ----- 도움말과 명령 선택 ------------------------------------------------------------------------

HELP_CASES = (
    Cli("help-short", "-h는 사용법 본문 전체를 표준 출력에 쓰고 0으로 끝난다", f"{MAIN}:621",
        ("-h",), 0, "$USAGE", ""),
    Cli("help-long", "--help도 같은 본문이다", "docs/usage.md#빌드하고-예제-실행하기",
        ("--help",), 0, "$USAGE", ""),
    Cli("help-extra", "--help 뒤에 인수가 있으면 도움말이 아니라 알 수 없는 명령 '--help'다", f"{MAIN}:619",
        ("--help", "extra"), 2, "", usage("unknown command '--help'")),
    Cli("no-arguments", "인수가 없으면 명령과 소스를 요구한다", f"{MAIN}:674",
        (), 2, "", usage("expected a command and a source file")),
    Cli("command-only", "알 수 없는 이름 하나만 주면 명령보다 인수 개수를 먼저 본다", f"{MAIN}:674",
        ("frobnicate",), 2, "", usage("expected a command and a source file")),
    Cli("unknown-command", "알 수 없는 명령은 그 이름을 따옴표로 보여 준다", f"{MAIN}:763",
        ("frobnicate", "app.sal"), 2, "", usage("unknown command 'frobnicate'"), A),
    Cli("check-control", "대조군: 사용법 오류 사례가 쓰는 app.sal은 검사를 통과한다", "docs/usage.md#빌드하고-예제-실행하기",
        ("check", "app.sal"), 0, "", "", A),
)

# ----- 단위 표시·입력 ----------------------------------------------------------------------------

UNIT_GUIDE = "docs/guide/tools.md#formatting-and-reading-quantities"
UNITS_CASES = (
    Cli("units-measurement", "앞자리 0과 출처의 소수 자릿수를 보존한다", UNIT_GUIDE,
        ("units", "format", "--kind", "measurement", ".0500", " mg "), 0, "0.0500 mg\n", ""),
    Cli("units-no-symbol", "공백만으로는 단위를 명시할 수 없다", UNIT_GUIDE,
        ("units", "format", "1", " \t"), 1, "", "<units>:1:1: [E_UNIT] missing explicit unit\n"),
    Cli("units-extra-field", "수량 뒤의 숫자를 지수로 해석하지 않는다", UNIT_GUIDE,
        ("units", "parse-entry", "1 mg 5"), 1, "",
        "<units>:1:1: [E_UNIT] unit exponents must be attached to the unit symbol\n"),
    Cli("units-explicit-alias", "허용한 단위 전체만 치환하고 두 형식을 함께 출력한다", UNIT_GUIDE,
        ("units", "parse-entry", "--allow-alias", "ml=mL,mmHg=mm[Hg]", "10.0 ml"), 0,
        '{"dose_display":"10 mL","measurement_display":"10.0 mL","unit":"mL"}\n', ""),
    Cli("units-relabel", "값을 환산하지 않고 단위를 바꾸는 옵션은 사용법 오류다", UNIT_GUIDE,
        ("units", "parse-entry", "--allow-alias", "mg=g", "2 mg"), 2, "",
        subcommand_usage("invalid --allow-alias pair (see 'salus units --help')")),
    Cli("units-duplicate-alias", "옵션을 나누어 주더라도 중복 별칭은 거부한다", UNIT_GUIDE,
        ("units", "parse-entry", "--allow-alias", "ml=mL", "--allow-alias", "ml=mL", "1 ml"), 2, "",
        subcommand_usage("duplicate --allow-alias entry")),
)

# ----- fmt와 inspect의 인수 ----------------------------------------------------------------------

FMT_CASES = (
    Cli("fmt-no-file", "fmt 뒤에 아무것도 없으면 파일이나 --stdin을 요구한다", f"{MAIN}:190",
        ("fmt",), 2, "", usage("fmt requires a file or --stdin")),
    Cli("fmt-option-as-file", "마지막 인수가 --stdin이 아닌 옵션이면 파일로 읽지 않는다", f"{MAIN}:193",
        ("fmt", "--check"), 2, "", usage("fmt requires a file or --stdin")),
    Cli("fmt-unknown-option", "모르는 fmt 옵션", f"{MAIN}:188",
        ("fmt", "--bogus", "app.sal"), 2, "", usage("invalid or repeated fmt option"), A),
    Cli("fmt-repeated-check", "--check를 두 번 쓰면 거부한다", f"{MAIN}:188",
        ("fmt", "--check", "--check", "app.sal"), 2, "", usage("invalid or repeated fmt option"), A),
    Cli("fmt-tabs-and-width", "--use-tabs와 --indent-width는 함께 쓸 수 없다", "docs/usage.md#소스-서식-지정하기",
        ("fmt", "--use-tabs", "--indent-width", "2", "app.sal"), 2, "", usage("invalid or repeated fmt option"), A),
    Cli("fmt-check-and-editor", "--check와 편집기용 --editor는 함께 쓸 수 없다", f"{MAIN}:177",
        ("fmt", "--check", "--editor", "app.sal"), 2, "", usage("invalid or repeated fmt option"), A),
    Cli("fmt-width-without-file", "파일 없이 끝난 --indent-width N은 값 있는 옵션이 불완전한 것으로 본다", f"{MAIN}:180",
        ("fmt", "--indent-width", "2"), 2, "", usage("invalid or repeated fmt option")),
    Cli("fmt-width-zero", "들여쓰기 폭의 하한 바깥 0", "docs/usage.md#소스-서식-지정하기",
        ("fmt", "--indent-width", "0", "app.sal"), 2, "", usage("--indent-width requires an integer from 1 to 16"), A),
    Cli("fmt-width-seventeen", "들여쓰기 폭의 상한 바깥 17", "docs/usage.md#소스-서식-지정하기",
        ("fmt", "--indent-width", "17", "app.sal"), 2, "", usage("--indent-width requires an integer from 1 to 16"), A),
    Cli("fmt-width-text", "숫자가 아닌 폭", f"{MAIN}:184",
        ("fmt", "--indent-width", "2x", "app.sal"), 2, "", usage("--indent-width requires an integer from 1 to 16"), A),
    Cli("fmt-width-one", "하한 1을 받아 공백 하나로 들여쓴다", "docs/usage.md#소스-서식-지정하기",
        ("fmt", "--indent-width", "1", "app.sal"), 0,
        'module app;\n\nfn main() {\n io::println("hi");\n}\n', "", A),
    Cli("fmt-width-sixteen", "상한 16을 받아 공백 16개로 들여쓴다", "docs/usage.md#소스-서식-지정하기",
        ("fmt", "--indent-width", "16", "app.sal"), 0,
        'module app;\n\nfn main() {\n' + " " * 16 + 'io::println("hi");\n}\n', "", A),
    Cli("fmt-default-width", "기본 들여쓰기는 공백 4개라 이미 정렬된 app.sal은 그대로 나온다", "docs/usage.md#소스-서식-지정하기",
        ("fmt", "app.sal"), 0, APP, "", A),
    Cli("fmt-unreadable", "읽을 수 없는 파일은 사용법 오류 2다", "docs/usage.md#소스-서식-지정하기",
        ("fmt", "missing.sal"), 2, "", usage("cannot read source to format")),
    Cli("fmt-directory", "디렉터리도 읽을 수 없는 소스다", "compiler/prototype/cli_file.hpp:13",
        ("fmt", "sub"), 2, "", usage("cannot read source to format"), ("sub/inner.sal",)),
    Cli("fmt-stdin-read-error",
        "결함 의심: 표준 입력 읽기 오류(디렉터리)를 빈 입력으로 읽어 E_SYNTAX와 1을 낸다. 문서는 읽기 오류에 2를 약속한다",
        "docs/usage.md#소스-서식-지정하기", ("fmt", "--stdin"), 1, "",
        "<stdin>:1:1: [E_SYNTAX] a Salus source file must begin with 'module <name>;', e.g. module clinic.dosing;\n",
        stdin=STDIN_IS_DIRECTORY),
    Cli("inspect-no-file", "inspect에는 파일이나 표준 입력이 필요하다", f"{MAIN}:628",
        ("inspect",), 2, "", usage("expected inspect [--project FILE.salproj] (FILE | --stdin [NAME])")),
    Cli("inspect-two-files", "inspect에 인수 둘", f"{MAIN}:628",
        ("inspect", "a.sal", "b.sal"), 2, "", usage("expected inspect [--project FILE.salproj] (FILE | --stdin [NAME])")),
    Cli("inspect-stdin-extra", "경로를 붙인 표준 입력 뒤의 인수를 선언 파일 읽기 전에 거부한다", f"{MAIN}:628",
        ("inspect", "--project", "missing.salproj", "--stdin", "a.sal", "b.sal"), 2, "",
        usage("expected inspect [--project FILE.salproj] (FILE | --stdin [NAME])")),
    Cli("inspect-project-suffix", "--project 뒤에는 .salproj 파일이 필요하다", f"{MAIN}:628",
        ("inspect", "--project", "a.sal", "--stdin", "a.sal"), 2, "", usage("--project expects a .salproj file")),
    Cli("inspect-unreadable", "inspect가 읽지 못한 문서", f"{MAIN}:631",
        ("inspect", "missing.sal"), 2, "", usage("cannot read document to inspect")),
)

# ----- check의 인수와 경계값 ---------------------------------------------------------------------

CHECK_USAGE = "expected check [--library] [--max-errors N] [--project FILE.salproj] FILE or --stdin NAME"
CHECK_CASES = (
    Cli("check-no-file", "check 뒤에 파일이 없다", f"{MAIN}:665",
        ("check",), 2, "", usage(CHECK_USAGE)),
    Cli("check-two-files", "check는 파일 하나만 받는다", f"{MAIN}:665",
        ("check", "app.sal", "extra"), 2, "", usage(CHECK_USAGE), A),
    Cli("check-repeated-limit", "--max-errors를 두 번 쓰면 두 번째가 파일 자리로 남아 check 사용법 오류다", f"{MAIN}:649",
        ("check", "--max-errors", "1", "--max-errors", "2", "app.sal"), 2, "", usage(CHECK_USAGE), A),
    Cli("check-limit-zero", "--max-errors 0은 양수가 아니다", f"{MAIN}:653",
        ("check", "--max-errors", "0", "app.sal"), 2, "", usage("--max-errors expects a positive unsigned integer"), A),
    Cli("check-limit-negative", "음수 --max-errors", f"{MAIN}:652",
        ("check", "--max-errors", "-1", "app.sal"), 2, "", usage("--max-errors expects a positive unsigned integer"), A),
    Cli("check-limit-text", "숫자가 아닌 --max-errors", f"{MAIN}:652",
        ("check", "--max-errors", "many", "app.sal"), 2, "", usage("--max-errors expects a positive unsigned integer"), A),
    Cli("check-limit-max", "32비트 부호 없는 최댓값 4294967295를 받는다", "docs/usage.md#여러-진단을-한-번에-확인하기",
        ("check", "--max-errors", "4294967295", "app.sal"), 0, "", "", A),
    Cli("check-limit-overflow", "4294967296은 범위를 넘는다", f"{MAIN}:652",
        ("check", "--max-errors", "4294967296", "app.sal"), 2, "", usage("--max-errors expects a positive unsigned integer"), A),
    Cli("check-project-not-manifest", "check --project에는 .salproj만 받는다", f"{MAIN}:646",
        ("check", "--project", "app.sal", "app.sal"), 2, "", usage("--project expects a .salproj file"), A),
    Cli("check-stdin-label", "--stdin NAME은 표준 입력을 읽고 진단에 NAME을 쓴다", "docs/usage.md#빌드하고-예제-실행하기",
        ("check", "--stdin", "buffer.sal"), 1, "",
        "buffer.sal:4:5: [E_NAME] unknown function `absent`; define it with `fn absent(...)` or check the spelling\n",
        stdin=BAD),
    Cli("check-stdin-literal", "--stdin 하나만 주면 그 이름의 파일을 읽으려 한다", f"{MAIN}:661",
        ("check", "--stdin"), 2, "", "salus: cannot read '--stdin'\n"),
    Cli("check-stdin-read-error",
        "결함 의심: 표준 입력 읽기 오류(디렉터리)를 빈 소스로 검사한다. main.cpp는 이때 'cannot read standard input'과 2를 의도한다",
        f"{MAIN}:667", ("check", "--stdin", "buffer.sal"), 1, "",
        "buffer.sal:1:1: [E_SYNTAX] a Salus source file must begin with 'module <name>;', e.g. module clinic.dosing;\n",
        stdin=STDIN_IS_DIRECTORY),
)

# ----- run·build·debug·emit-llvm의 옵션 ----------------------------------------------------------

V1_ZERO = "v1." + "0" * 64 + "." + "0" * 64  # 형식만 맞는 재현 지문
RUN_CASES = (
    Cli("run-engine-unknown", "run --engine은 ast, mir, native만 받는다", f"{MAIN}:690",
        ("run", "--engine", "js", "app.sal"), 2, "", usage("expected --engine ast, mir or native"), A),
    Cli("run-engine-repeated", "--engine을 두 번 쓰면 반복 옵션이다", f"{MAIN}:688",
        ("run", "--engine", "mir", "--engine", "ast", "app.sal"), 2, "",
        usage("unknown, incomplete or repeated option '--engine'"), A),
    Cli("run-option-unknown", "모르는 옵션은 그 이름을 보여 준다", f"{MAIN}:739",
        ("run", "--bogus", "app.sal"), 2, "", usage("unknown, incomplete or repeated option '--bogus'"), A),
    Cli("run-schedule-without-value", "값 없이 끝난 --schedule은 불완전한 옵션이다(마지막 인수는 늘 소스다)", f"{MAIN}:733",
        ("run", "--schedule", "app.sal"), 2, "", usage("unknown, incomplete or repeated option '--schedule'"), A),
    Cli("run-schedule-unknown", "모르는 스케줄 순서 이름", "docs/usage.md#채널의-수신-순서-확인하기",
        ("run", "--schedule", "random", "app.sal"), 2, "", usage("unknown scheduling order 'random'"), A),
    Cli("run-editor", "run은 --editor를 받지 않는다(실행 명령 중에는 debug만 받는다. fmt --editor·replay --debug --editor는 별도다)", f"{MAIN}:699",
        ("run", "--editor", "app.sal"), 2, "", usage("unknown, incomplete or repeated option '--editor'"), A),
    Cli("run-explore-repeated", "--explore-schedules 반복", f"{MAIN}:705",
        ("run", "--explore-schedules", "--explore-schedules", "app.sal"), 2, "",
        usage("unknown, incomplete or repeated option '--explore-schedules'"), A),
    Cli("run-fingerprint-invalid", "--expect-replay 값의 형식이 틀렸다", f"{MAIN}:713",
        ("run", "--expect-replay", "zzz", "app.sal"), 2, "", usage("invalid replay fingerprint"), A),
    Cli("run-bound-zero-schedules", "--max-schedules 0은 거부한다", f"{MAIN}:720",
        ("run", "--max-schedules", "0", "app.sal"), 2, "", usage("invalid or repeated exploration bound"), A),
    Cli("run-bound-text", "숫자가 아닌 --schedule-depth", f"{MAIN}:719",
        ("run", "--schedule-depth", "x", "app.sal"), 2, "", usage("invalid or repeated exploration bound"), A),
    Cli("run-bound-repeated", "--schedule-depth를 두 번 쓰면 반복된 탐색 한계다", f"{MAIN}:719",
        ("run", "--schedule-depth", "1", "--schedule-depth", "2", "--explore-schedules", "app.sal"), 2, "",
        usage("invalid or repeated exploration bound"), A),
    Cli("run-bound-overflow", "--max-schedules 4294967296은 32비트를 넘는다", f"{MAIN}:718",
        ("run", "--explore-schedules", "--max-schedules", "4294967296", "app.sal"), 2, "",
        usage("invalid or repeated exploration bound"), A),
    Cli("run-schedule-path-invalid", "스케줄 경로 토큰은 v1으로 시작한다", f"{MAIN}:724",
        ("run", "--schedule-path", "v2", "app.sal"), 2, "",
        usage("invalid schedule path (expected v1 or v1.TASK/WIDTH...)"), A),
    Cli("run-record-explore", "--record는 탐색과 함께 쓸 수 없다", f"{MAIN}:743",
        ("run", "--record", "r.salrec", "--explore-schedules", "app.sal"), 2, "",
        usage("--record requires an ordinary run with an optional named schedule"), A),
    Cli("run-embed-without-record", "--embed-input은 --record가 있어야 한다", f"{MAIN}:744",
        ("run", "--embed-input", "app.sal"), 2, "", usage("--embed-input requires --record"), A),
    Cli("run-explore-and-schedule", "탐색과 이름 있는 스케줄은 하나만 고른다", f"{MAIN}:745",
        ("run", "--explore-schedules", "--schedule", "sender-first", "app.sal"), 2, "",
        usage("select one of --schedule, --schedule-path and --explore-schedules"), A),
    Cli("run-schedule-and-path", "이름 있는 스케줄과 경로 토큰도 하나만 고른다", f"{MAIN}:745",
        ("run", "--schedule", "sender-first", "--schedule-path", "v1", "app.sal"), 2, "",
        usage("select one of --schedule, --schedule-path and --explore-schedules"), A),
    Cli("run-bound-without-explore", "탐색 한계는 --explore-schedules가 있어야 한다", f"{MAIN}:747",
        ("run", "--max-schedules", "2", "app.sal"), 2, "", usage("exploration bounds require --explore-schedules"), A),
    Cli("run-fingerprint-without-explore", "--fingerprint는 탐색 보고서에만 붙는다", f"{MAIN}:749",
        ("run", "--fingerprint", "app.sal"), 2, "", usage("--fingerprint requires --explore-schedules"), A),
    Cli("run-debug-sources-without-explore", "--debug-sources는 탐색이 먼저 필요하다", f"{MAIN}:753",
        ("run", "--debug-sources", "1", "app.sal"), 2, "", usage("--debug-sources requires --explore-schedules"), A),
    Cli("run-debug-sources-without-fingerprint", "협상은 늘 --fingerprint와 함께다", "docs/08-roadmap.md#다음-세션에서-이어갈-위치",
        ("run", "--explore-schedules", "--debug-sources", "1", "app.sal"), 2, "",
        usage("--debug-sources requires --fingerprint"), A),
    Cli("run-debug-sources-version", "소스 목록 판은 1만 안다", f"{MAIN}:755",
        ("run", "--explore-schedules", "--fingerprint", "--debug-sources", "2", "app.sal"), 2, "",
        usage("unsupported --debug-sources protocol (this salus supports 1)"), A),
    Cli("run-expect-replay-without-path", "--expect-replay는 --schedule-path를 재현할 때만 쓴다", f"{MAIN}:757",
        ("run", "--expect-replay", V1_ZERO, "app.sal"), 2, "", usage("--expect-replay requires --schedule-path"), A),
    Cli("run-trace-mir-ast", "AST 실행에는 MIR 적중 추적이 없다", f"{MAIN}:758",
        ("run", "--engine", "ast", "--trace-mir", "app.sal"), 2, "", usage("--trace-mir requires a MIR backend"), A),
    Cli("run-trace-mir-default", "기본 run(MIR)은 --trace-mir를 받아 적중을 기록한다", f"{MAIN}:758",
        ("run", "--trace-mir", "app.sal"), 0, "hi\n", "hit mir.return 4:5\n", A),
    Cli("run-native-explore", "네이티브 실행은 --explore-schedules를 지원하지 않는다", f"{MAIN}:759",
        ("run", "--engine", "native", "--explore-schedules", "app.sal"), 2, "",
        usage("--explore-schedules requires ast or mir engine"), A),
    Cli("run-native-record", "네이티브 실행은 --record를 지원하지 않는다", f"{MAIN}:761",
        ("run", "--engine", "native", "--record", "r.salrec", "app.sal"), 2, "",
        usage("--record requires ast or mir engine"), A),
    Cli("build-output-repeated", "-o를 두 번 쓰면 반복 옵션이다", f"{MAIN}:693",
        ("build", "-o", "out", "-o", "out2", "app.sal"), 2, "", usage("unknown, incomplete or repeated option '-o'"), A),
    Cli("build-input", "네이티브 명령은 --input을 받지 않는다(실행 파일이 실행 시점에 받는다)", f"{MAIN}:725",
        ("build", "-o", "out", "--input", "in.txt", "app.sal"), 2, "",
        usage("unknown, incomplete or repeated option '--input'"), ("app.sal", "in.txt")),
    Cli("build-debug-sources", "build는 탐색 협상 옵션을 받지 않는다", "docs/08-roadmap.md#다음-세션에서-이어갈-위치",
        ("build", "-o", "out", "--debug-sources", "1", "app.sal"), 2, "",
        usage("unknown, incomplete or repeated option '--debug-sources'"), A),
    Cli("emit-llvm-output", "-o는 build에만 있다", f"{MAIN}:693",
        ("emit-llvm", "-o", "x", "app.sal"), 2, "", usage("unknown, incomplete or repeated option '-o'"), A),
    Cli("debug-keep-sources-without-record", "--keep-sources는 --record와만 쓴다(디렉터리를 만들지 않는다)",
        "docs/usage.md#판별-원문을-저장하고-여러-판-기록을-재생하기",
        ("debug", "--keep-sources", "kept", "app.sal"), 2, "", usage("--keep-sources requires --record"), A),
    Cli("run-keep-sources", "--keep-sources는 debug에만 있다", "docs/usage.md#판별-원문을-저장하고-여러-판-기록을-재생하기",
        ("run", "--record", "r.salrec", "--keep-sources", "kept", "app.sal"), 2, "",
        usage("unknown, incomplete or repeated option '--keep-sources'"), A),
    Cli("debug-keep-sources-single-source", "단일 소스 프로그램도 판별 원문 저장소를 받는다(첫 프롬프트의 q는 시작 전 중단 기록)",
        "docs/usage.md#단일-소스-프로그램의-여러-판중단-디버그-기록-재생하기",
        ("debug", "--record", "r.salrec", "--keep-sources", "kept", "app.sal"), 0, "",
        "Salus debugger: app.sal, 1 executable line. Type 'help' for commands; 'c' starts the program.\n"
        "(salus) [session ended]\n", A, stdin="q\n"),
    Cli("debug-editor-without-channels", "debug --editor는 디스크립터 3·4가 열려 있어야 한다", f"{MAIN}:760",
        ("debug", "--editor", "app.sal"), 2, "",
        usage("debug --editor requires a readable descriptor 3 and a writable descriptor 4"), A),
    Cli("emit-llvm-no-runtime-refused", "런타임을 부르는 프로그램의 --no-salus-runtime은 사용법 본문 없이 2로 거부한다",
        "docs/usage.md#emit-llvm-출력을-직접-링크하기", ("emit-llvm", "--no-salus-runtime", "app.sal"), 2, "",
        "salus: --no-salus-runtime: this program calls the Salus runtime; link the ordinary emit-llvm output "
        "with libsalus_rt.a or use salus build\n", A),
    Cli("build-compiler-fails", "C++ 컴파일러가 실패하면 사용법 본문 없이 2다", f"{MAIN}:455",
        ("build", "-o", "out", "app.sal"), 2, "", "salus: native compilation or linking failed\n",
        ("app.sal", "fail-cc"), env=(("SALUS_CLANGXX", "$DIR/fail-cc"),)),
)

# ----- 스케줄 탐색의 한계와 종료 코드 3 -----------------------------------------------------------

EXPLORE_CASES = (
    Cli("explore-single-schedule", "태스크가 없으면 한 번 실행해 완료(0)다. 기본 한계는 256과 8이다",
        "docs/usage.md#태스크-스케줄을-탐색하고-실패를-재현하기", ("run", "--explore-schedules", "app.sal"), 0,
        '{"status":"complete","runs":1,"maxSchedules":256,"maxDepth":8,"runLimit":false,"depthLimit":false,'
        '"outcomes":[{"result":null,"runs":1,"schedulePath":"v1"}]}\n', "", A),
    Cli("explore-complete", "자식 하나의 세 순서를 모두 보면 완료(0)이고 탐색 중 출력은 버린다",
        "docs/usage.md#태스크-스케줄을-탐색하고-실패를-재현하기", ("run", "--explore-schedules", "one_child.sal"), 0,
        '{"status":"complete","runs":3,"maxSchedules":256,"maxDepth":8,"runLimit":false,"depthLimit":false,'
        '"outcomes":[{"result":null,"runs":3,"schedulePath":"v1"}]}\n', "", ("one_child.sal",)),
    Cli("explore-depth-zero", "--schedule-depth 0은 받되 첫 선택에서 깊이 한계에 걸려 3이다", f"{MAIN}:315",
        ("run", "--explore-schedules", "--schedule-depth", "0", "race.sal"), 3,
        '{"status":"limited","runs":1,"maxSchedules":256,"maxDepth":0,"runLimit":false,"depthLimit":true,'
        '"outcomes":[{"result":1,"runs":1,"schedulePath":"v1"}]}\n', "", ("race.sal",)),
    Cli("explore-depth-zero-mir", "MIR 탐색도 같은 보고서와 3이다",
        "tests/prototype/golden/usage.txt (an AST or MIR exploration gives the same tokens, identity and report)",
        ("run", "--engine", "mir", "--explore-schedules", "--schedule-depth", "0", "race.sal"), 3,
        '{"status":"limited","runs":1,"maxSchedules":256,"maxDepth":0,"runLimit":false,"depthLimit":true,'
        '"outcomes":[{"result":1,"runs":1,"schedulePath":"v1"}]}\n', "", ("race.sal",)),
    Cli("explore-one-run", "--max-schedules 1이면 실행 횟수 한계로 3이다", "docs/usage.md#태스크-스케줄을-탐색하고-실패를-재현하기",
        ("run", "--explore-schedules", "--max-schedules", "1", "race.sal"), 3,
        '{"status":"limited","runs":1,"maxSchedules":1,"maxDepth":8,"runLimit":true,"depthLimit":false,'
        '"outcomes":[{"result":1,"runs":1,"schedulePath":"v1"}]}\n', "", ("race.sal",)),
    Cli("explore-panic", "실패하는 순서를 찾으면 panic 보고서(stdout)와 진단(stderr), 종료 코드 1이다. 실패 전 결과도 남긴다",
        "docs/usage.md#태스크-스케줄을-탐색하고-실패를-재현하기", ("run", "--explore-schedules", "flaky.sal"), 1,
        '{"status":"panic","runs":6,"maxSchedules":256,"maxDepth":8,"runLimit":false,"depthLimit":false,'
        '"outcomes":[{"result":null,"runs":5,"schedulePath":"v1"}],'
        '"failure":{"code":"E_RUNTIME","line":5,"column":5,"schedulePath":"v1.0/2.1/2.1/2"}}\n',
        "flaky.sal:5:5: [E_RUNTIME] assertion failed\n", ("flaky.sal",)),
    Cli("explore-max-bounds", "두 한계 모두 4294967295까지 받는다", f"{MAIN}:718",
        ("run", "--explore-schedules", "--max-schedules", "4294967295", "--schedule-depth", "4294967295", "app.sal"), 0,
        '{"status":"complete","runs":1,"maxSchedules":4294967295,"maxDepth":4294967295,"runLimit":false,'
        '"depthLimit":false,"outcomes":[{"result":null,"runs":1,"schedulePath":"v1"}]}\n', "", A),
)

# ----- project, verify, project --check ----------------------------------------------------------

PROJECT_CASES = (
    Cli("project-no-file", "project 뒤에는 .salproj 하나가 와야 한다", f"{MAIN}:605",
        ("project",), 2, "", usage("expected project or verify followed by a .salproj file")),
    Cli("verify-two-files", "verify에 인수 둘", f"{MAIN}:605",
        ("verify", "a.salproj", "b.salproj"), 2, "", usage("expected project or verify followed by a .salproj file")),
    Cli("project-not-manifest", "project에 .sal을 주면 거부한다", f"{MAIN}:498",
        ("project", "app.sal"), 2, "", usage("expected a .salproj file"), A),
    Cli("verify-not-manifest", "verify에 .sal을 주면 거부한다", f"{MAIN}:498",
        ("verify", "app.sal"), 2, "", usage("expected a .salproj file"), A),
    Cli("project-json", "project는 entry·checks·requirements를 매니페스트 디렉터리 기준 절대 경로 JSON으로 쓴다",
        "docs/usage.md#salproj로-프로그램과-검증-자료-공유하기", ("project", "good.salproj"), 0,
        '{"salusProject":1,"entry":"$JSON_DIR/ok.sal","checks":"$JSON_DIR/ok.sal",'
        '"requirements":"$JSON_DIR/one-id.txt"}\n', "",
        ("good.salproj",)),
    Cli("project-json-without-requirements", "requirements가 없으면 null이고 checks는 entry다",
        "docs/usage.md#salproj로-프로그램과-검증-자료-공유하기", ("project", "bare.salproj"), 0,
        '{"salusProject":1,"entry":"$JSON_DIR/ok.sal","checks":"$JSON_DIR/ok.sal","requirements":null}\n', "",
        ("bare.salproj",)),
    Cli("project-json-missing-entry", "project는 대상 파일을 열지 않는다(없는 entry도 경로만 쓴다)",
        "docs/usage.md#salproj로-프로그램과-검증-자료-공유하기", ("project", "ghost.salproj"), 0,
        '{"salusProject":1,"entry":"$JSON_DIR/ghost.sal","checks":"$JSON_DIR/ghost.sal","requirements":null}\n', "",
        ("ghost.salproj",)),
    Cli("project-check-ok", "project --check FILE은 선언만 검사하고 출력 없이 0이다", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("project", "--check", "ghost.salproj"), 0, "", "", ("ghost.salproj",)),
    Cli("project-check-diagnostic", "선언 오류는 E_PROJECT와 1이다", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("project", "--check", "typo.salproj"), 1, "",
        "typo.salproj:2:1: [E_PROJECT] unknown manifest key 'chekcs'; expected 'entry', 'checks', 'requirements', "
        "'runtime_backend', 'kcenon_adapters', 'report', 'report_format', or 'data'\n",
        ("typo.salproj",)),
    Cli("project-check-stdin-ok", "--check --stdin NAME은 표준 입력의 선언을 검사한다", f"{MAIN}:595",
        ("project", "--check", "--stdin", "buffer.salproj"), 0, "", "", stdin='entry "x.sal";\n'),
    Cli("project-check-stdin-label", "표준 입력의 진단은 NAME으로 표시한다", f"{MAIN}:601",
        ("project", "--check", "--stdin", "buffer.salproj"), 1, "",
        "buffer.salproj:1:7: [E_PROJECT] expected a double-quoted path after 'entry', found identifier 'x'\n",
        stdin="entry x;\n"),
    Cli("project-check-no-file", "--check 뒤에 파일이 없다", f"{MAIN}:596",
        ("project", "--check"), 2, "", usage("expected project --check FILE or project --check --stdin NAME")),
    Cli("project-check-two-files", "--check 뒤에 파일 둘", f"{MAIN}:596",
        ("project", "--check", "a.salproj", "b.salproj"), 2, "",
        usage("expected project --check FILE or project --check --stdin NAME")),
    Cli("project-check-stdin-without-name", "--stdin 뒤에 NAME이 없으면 '--stdin'이라는 파일로 본다", f"{MAIN}:597",
        ("project", "--check", "--stdin"), 2, "", usage("cannot read project manifest '--stdin'")),
    Cli("project-check-unreadable", "열 수 없는 선언 파일은 E_PROJECT_IO가 아닌 사용법 오류 2다",
        "spec/diagnostics.md#프로젝트-파일과-검증-진단", ("project", "--check", "missing.salproj"), 2, "",
        usage("cannot read project manifest 'missing.salproj'")),
    Cli("verify-stages", "verify는 진입 검사(출력 없음), 요구사항 추적, AST·MIR·네이티브 테스트 순으로 출력한다",
        "docs/usage.md#salproj로-프로그램과-검증-자료-공유하기", ("verify", "good.salproj"), 0,
        "REQ-ONE [requirement]\n  implementation $DIR/ok.sal:4:4 one\n  test $DIR/ok.sal:14:4 checks_one\n"
        "1 IDs, 0 issues (static links)\npassed checks_one ($DIR/ok.sal:14)\n1 passed, 0 failed, 0 errors\n", "",
        ("good.salproj", "ok.sal", "one-id.txt")),
    Cli("verify-without-requirements", "requirements가 없으면 추적 단계를 건너뛴다", f"{MAIN}:509",
        ("verify", "bare.salproj"), 0, "passed checks_one ($DIR/ok.sal:14)\n1 passed, 0 failed, 0 errors\n", "",
        ("bare.salproj", "ok.sal")),
    Cli("verify-stops-at-check", "진입 검사가 실패하면 그 진단과 1로 끝나고 뒤 단계를 실행하지 않는다", f"{MAIN}:508",
        ("verify", "badsrc.salproj"), 1, "",
        "$DIR/bad.sal:4:5: [E_NAME] unknown function `absent`; define it with `fn absent(...)` or check the spelling\n",
        ("badsrc.salproj", "bad.sal")),
    Cli("verify-stops-at-trace", "추적 단계의 누락은 1이고 테스트를 실행하지 않는다", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("verify", "missids.salproj"), 1,
        "REQ-ONE [requirement]\n  implementation $DIR/ok.sal:4:4 one\n  test $DIR/ok.sal:14:4 checks_one\n"
        "REQ-TWO [requirement]\n2 IDs, 2 issues (static links)\n",
        "$DIR/more.txt:2:1: [E_TRACE_IMPLEMENTATION] no implementation for REQ-TWO\n"
        "$DIR/more.txt:2:1: [E_TRACE_TEST] no verification test for REQ-TWO\n",
        ("missids.salproj", "ok.sal", "more.txt")),
    Cli("verify-needs-a-test", "검증에는 #[test]가 하나 이상 필요하다(E_TEST_NONE, 1)", "docs/usage.md#salproj로-프로그램과-검증-자료-공유하기",
        ("verify", "untested.salproj"), 1, "0 passed, 0 failed, 1 errors\n",
        "$DIR/empty.sal:1:1: [E_TEST_NONE] no #[test] functions found\n", ("untested.salproj", "empty.sal")),
)

# ----- 파일 읽기 실패와 E_PROJECT_IO -------------------------------------------------------------

PROJECT_IO = "missing.salproj:1:1: [E_PROJECT_IO] cannot read the project manifest\n"
IO_CASES = (
    Cli("check-unreadable", "check가 읽지 못한 소스는 경로를 따옴표로 보여 주고 사용법 본문 없이 2다", f"{MAIN}:484",
        ("check", "missing.sal"), 2, "", "salus: cannot read 'missing.sal'\n"),
    Cli("run-unreadable", "run도 같다", f"{MAIN}:484",
        ("run", "missing.sal"), 2, "", "salus: cannot read 'missing.sal'\n"),
    Cli("run-directory", "디렉터리는 읽을 수 없는 소스다", "compiler/prototype/cli_file.hpp:13",
        ("run", "sub"), 2, "", "salus: cannot read 'sub'\n", ("sub/inner.sal",)),
    Cli("run-input-unreadable", "--input 파일을 읽지 못하면 실행 전에 2다", f"{MAIN}:372",
        ("run", "--input", "missing.txt", "app.sal"), 2, "", "salus: cannot read program input file\n", A),
    Cli("run-project-io", "run이 읽지 못한 선언 파일은 E_PROJECT_IO와 2다", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("run", "missing.salproj"), 2, "", PROJECT_IO),
    Cli("verify-project-io", "verify도 E_PROJECT_IO와 2다", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("verify", "missing.salproj"), 2, "", PROJECT_IO),
    Cli("check-project-io", "check FILE.salproj도 같다", f"{MAIN}:767",
        ("check", "missing.salproj"), 2, "", PROJECT_IO),
    Cli("check-option-project-io", "check --project의 선언 파일도 같다", f"{MAIN}:647",
        ("check", "--project", "missing.salproj", "app.sal"), 2, "", PROJECT_IO, A),
    Cli("project-project-io", "project도 같다", f"{MAIN}:499",
        ("project", "missing.salproj"), 2, "", PROJECT_IO),
    Cli("test-project-io", "test --project의 선언 파일은 보고서의 오류 하나와 2다", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("test", "--project", "missing.salproj", "ok.sal"), 2, "0 passed, 0 failed, 1 errors\n", PROJECT_IO, ("ok.sal",)),
    Cli("test-target-project-io", "test FILE.salproj도 같다", f"{TEST_CPP}:351",
        ("test", "missing.salproj"), 2, "0 passed, 0 failed, 1 errors\n", PROJECT_IO),
    Cli("trace-project-io", "trace FILE.salproj는 추적 요약과 2다", f"{TRACE_CPP}:190",
        ("trace", "missing.salproj"), 2, "0 IDs, 1 issues (static links)\n", PROJECT_IO),
    Cli("run-project-diagnostic", "선언의 문법 오류는 E_PROJECT와 1이다", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("run", "typo.salproj"), 1, "",
        "typo.salproj:2:1: [E_PROJECT] unknown manifest key 'chekcs'; expected 'entry', 'checks', 'requirements', "
        "'runtime_backend', 'kcenon_adapters', 'report', 'report_format', or 'data'\n",
        ("typo.salproj",)),
    Cli("test-project-diagnostic", "test의 선언 오류는 보고서의 오류 하나와 1이다", f"{TEST_CPP}:356",
        ("test", "typo.salproj"), 1, "0 passed, 0 failed, 1 errors\n",
        "typo.salproj:2:1: [E_PROJECT] unknown manifest key 'chekcs'; expected 'entry', 'checks', 'requirements', "
        "'runtime_backend', 'kcenon_adapters', 'report', 'report_format', or 'data'\n",
        ("typo.salproj",)),
    Cli("run-project-missing-entry", "선언은 읽었지만 entry가 없으면 그 절대 경로로 'cannot read'와 2다", f"{MAIN}:486",
        ("run", "ghost.salproj"), 2, "", "salus: cannot read '$DIR/ghost.sal'\n", ("ghost.salproj",)),
    Cli("verify-project-missing-entry", "verify의 진입 검사도 같다", f"{MAIN}:507",
        ("verify", "ghost.salproj"), 2, "", "salus: cannot read '$DIR/ghost.sal'\n", ("ghost.salproj",)),
)

# ----- replay의 인수 ----------------------------------------------------------------------------

RECORD = (("run", "--record", "r.salrec", "app.sal"),)  # 기본 MIR 엔진의 기록을 만든다(키는 $DIR/state 아래).
RECORD_AST = (("run", "--engine", "ast", "--record", "r.salrec", "app.sal"),)
REPLAY_CASES = (
    Cli("replay-no-recording", "replay 뒤에 기록 파일이 없다", f"{MAIN}:517",
        ("replay",), 2, "", usage("replay requires a recording")),
    Cli("replay-option-unknown", "모르는 replay 옵션", f"{MAIN}:534",
        ("replay", "r.salrec", "--bogus"), 2, "", usage("invalid or repeated replay option")),
    Cli("replay-option-repeated", "replay 옵션 반복", f"{MAIN}:534",
        ("replay", "r.salrec", "--debug", "--debug"), 2, "", usage("invalid or repeated replay option")),
    Cli("replay-debug-sources-without-info", "replay의 --debug-sources는 --info와만 쓴다", f"{MAIN}:537",
        ("replay", "r.salrec", "--debug-sources", "1"), 2, "", usage("--debug-sources requires --info")),
    Cli("replay-info-with-engine", "--info는 --debug-sources N 말고 다른 옵션과 섞지 않는다", f"{MAIN}:538",
        ("replay", "r.salrec", "--info", "--engine", "mir"), 2, "", usage("invalid or repeated replay option")),
    Cli("replay-debug-sources-version", "replay도 소스 목록 판 1만 안다", f"{MAIN}:539",
        ("replay", "r.salrec", "--info", "--debug-sources", "2"), 2, "",
        usage("unsupported --debug-sources protocol (this salus supports 1)")),
    Cli("replay-summary-without-negotiation", "--summary는 협상 질의(--info --debug-sources 1)에만 붙는다", f"{MAIN}:549",
        ("replay", "r.salrec", "--info", "--summary"), 2, "", usage("--summary requires --info --debug-sources 1")),
    Cli("replay-summary-alone", "--info 없는 --summary도 같은 문구다", f"{MAIN}:549",
        ("replay", "r.salrec", "--summary"), 2, "", usage("--summary requires --info --debug-sources 1")),
    Cli("replay-summary-repeated", "요약 질의의 옵션 반복", f"{MAIN}:550",
        ("replay", "r.salrec", "--info", "--debug-sources", "1", "--summary", "--summary"), 2, "",
        usage("invalid or repeated replay option")),
    Cli("replay-summary-with-engine", "요약 질의도 다른 옵션과 섞지 않는다", f"{MAIN}:550",
        ("replay", "r.salrec", "--summary", "--info", "--debug-sources", "1", "--engine", "mir"), 2, "",
        usage("invalid or repeated replay option")),
    Cli("replay-summary-of-a-run", "재생할 수 있는 기록의 요약은 협상 질의와 같은 바이트다(옵션 순서 무관)",
        "docs/usage.md#저장한-v2-기록을-디버거로-재생하기",
        ("replay", "r.salrec", "--summary", "--debug-sources", "1", "--info"), 0,
        '{"version":1,"engine":"mir","input":"empty","events":0}\n', "", A, prepare=RECORD),
    Cli("replay-summary-unreadable", "요약 질의도 읽을 수 없는 기록은 사용법 본문 없이 2다",
        "docs/usage.md#기록을-거부하는-경우",
        ("replay", "missing.salrec", "--info", "--debug-sources", "1", "--summary"), 2, "",
        "salus: cannot read a valid recording\n"),
    Cli("replay-engine-unknown", "replay --engine의 문구는 run과 다르다", f"{MAIN}:540",
        ("replay", "r.salrec", "--engine", "js"), 2, "", usage("expected --engine ast or mir")),
    Cli("replay-trace-mir-ast", "AST 재생에는 --trace-mir가 없다", f"{MAIN}:541",
        ("replay", "r.salrec", "--engine", "ast", "--trace-mir"), 2, "", usage("--trace-mir requires a MIR backend")),
    Cli("replay-debug-and-engine", "--debug는 MIR 디버거를 고르므로 --engine과 함께 쓰지 않는다", f"{MAIN}:542",
        ("replay", "r.salrec", "--debug", "--engine", "mir"), 2, "", usage("--debug selects the MIR debugger")),
    Cli("replay-editor-without-debug", "--editor는 --debug가 있어야 한다", f"{MAIN}:543",
        ("replay", "r.salrec", "--editor"), 2, "", usage("--editor requires --debug and editor descriptors 3 and 4")),
    Cli("replay-editor-without-channels", "--debug --editor도 디스크립터 3·4가 없으면 같은 오류다", f"{MAIN}:543",
        ("replay", "r.salrec", "--debug", "--editor"), 2, "",
        usage("--editor requires --debug and editor descriptors 3 and 4")),
    Cli("replay-unreadable", "읽을 수 없는 기록은 사용법 본문 없이 2다", "docs/usage.md#기록을-거부하는-경우",
        ("replay", "missing.salrec"), 2, "", "salus: cannot read a valid recording\n"),
    Cli("replay-ast-recording-trace-mir", "AST로 남긴 기록의 --trace-mir는 기록을 읽은 뒤 --engine mir를 안내한다", f"{MAIN}:578",
        ("replay", "r.salrec", "--trace-mir"), 2, "", usage("--trace-mir requires a MIR backend; add --engine mir"),
        A, prepare=RECORD_AST),
    Cli("replay-source-unreadable", "--source로 준 소스를 읽지 못하면 2다", f"{MAIN}:583",
        ("replay", "r.salrec", "--source", "missing.sal"), 2, "",
        "salus: cannot read recorded source; use --source FILE\n", A, prepare=RECORD),
    Cli("replay-sources-from-without-directory", "--sources-from 뒤에 디렉터리가 없다",
        "docs/usage.md#판별-원문을-저장하고-여러-판-기록을-재생하기",
        ("replay", "r.salrec", "--sources-from"), 2, "", usage("invalid or repeated replay option")),
    Cli("replay-sources-from-with-info", "--info는 --sources-from과 섞지 않는다",
        "docs/usage.md#판별-원문을-저장하고-여러-판-기록을-재생하기",
        ("replay", "r.salrec", "--info", "--sources-from", "kept"), 2, "", usage("invalid or repeated replay option")),
    Cli("replay-sources-from-plain-recording", "여러 판 기록이 아닌 기록에 --sources-from을 주면 소스를 읽기 전에 2다",
        "docs/usage.md#판별-원문을-저장하고-여러-판-기록을-재생하기",
        ("replay", "r.salrec", "--sources-from", "kept"), 2, "",
        "salus: --sources-from requires a recording of a linked debug session that reloaded function bodies\n", A,
        prepare=RECORD),
)

# ----- sources(원문 저장소의 정리)의 인수 -------------------------------------------------------

SOURCES_NEED = "sources requires a source store directory and at least one --keep SESSION.salrec"
SOURCES_CASES = (
    Cli("sources-no-directory", "sources 뒤에 저장소가 없다", "docs/usage.md#원문-저장소를-정리하기",
        ("sources",), 2, "", usage(SOURCES_NEED)),
    Cli("sources-no-keep", "남길 기록이 없으면 사용법 오류다(모든 항목을 지우는 형태가 없다)",
        "docs/usage.md#원문-저장소를-정리하기", ("sources", "kept"), 2, "", usage(SOURCES_NEED)),
    Cli("sources-prune-without-keep", "--prune만 주어도 같은 문구다", "docs/usage.md#원문-저장소를-정리하기",
        ("sources", "kept", "--prune"), 2, "", usage(SOURCES_NEED)),
    Cli("sources-option-first", "저장소 자리의 옵션은 저장소가 아니다", "docs/usage.md#원문-저장소를-정리하기",
        ("sources", "--keep", "r.salrec"), 2, "", usage(SOURCES_NEED)),
    Cli("sources-keep-without-recording", "--keep 뒤에 기록이 없다", "docs/usage.md#원문-저장소를-정리하기",
        ("sources", "kept", "--keep"), 2, "", usage("invalid or repeated sources option")),
    Cli("sources-prune-repeated", "--prune 반복", "docs/usage.md#원문-저장소를-정리하기",
        ("sources", "kept", "--keep", "r.salrec", "--prune", "--prune"), 2, "",
        usage("invalid or repeated sources option")),
    Cli("sources-option-unknown", "모르는 sources 옵션", "docs/usage.md#원문-저장소를-정리하기",
        ("sources", "kept", "--keep", "r.salrec", "--bogus"), 2, "", usage("invalid or repeated sources option")),
    Cli("sources-unreadable-recording", "읽을 수 없는 기록은 사용법 본문 없이 2이고 저장소를 열지 않는다",
        "docs/usage.md#원문-저장소를-정리하기", ("sources", "missing-store", "--keep", "missing.salrec"), 2, "",
        "salus: cannot determine the sources --keep recording 1 needs: cannot read a valid recording; nothing was "
        "removed\n"),
    Cli("sources-missing-store", "없는 저장소는 만들지 않고 2다", "docs/usage.md#원문-저장소를-정리하기",
        ("sources", "missing-store", "--keep", "r.salrec"), 2, "", "salus: cannot open the source store directory\n",
        A, prepare=RECORD),
    Cli("sources-store-is-a-file", "파일인 저장소는 거부한다", "docs/usage.md#원문-저장소를-정리하기",
        ("sources", "app.sal", "--keep", "r.salrec", "--prune"), 2, "",
        "salus: sources requires a directory that is not a symbolic link\n", A, prepare=RECORD),
)

# ----- salus test ------------------------------------------------------------------------------

TEST_CASES = (
    Cli("test-text-mixed", "결과 줄은 '상태 이름 (파일:행)', 실패 진단은 stderr, 끝에 요약 줄이다. 실패가 있으면 1",
        "docs/usage.md#salus-단위-테스트-실행하기", ("test", "suite.sal"), 1,
        "passed halves_even (suite.sal:10)\nfailed halves_odd (suite.sal:15)\nfailed returns_code (suite.sal:20)\n"
        "1 passed, 2 failed, 0 errors\n",
        "suite.sal:16:5: [E_RUNTIME] assertion failed\nsuite.sal:20:4: [E_TEST_RESULT] test returned a nonzero i32\n",
        ("suite.sal",)),
    Cli("test-text-mir", "--engines mir(공백 구분)도 같은 결과다", "docs/usage.md#salus-단위-테스트-실행하기",
        ("test", "--engines", "mir", "suite.sal"), 1,
        "passed halves_even (suite.sal:10)\nfailed halves_odd (suite.sal:15)\nfailed returns_code (suite.sal:20)\n"
        "1 passed, 2 failed, 0 errors\n",
        "suite.sal:16:5: [E_RUNTIME] assertion failed\nsuite.sal:20:4: [E_TEST_RESULT] test returned a nonzero i32\n",
        ("suite.sal",)),
    Cli("test-json-mixed", "JSON은 사례별 상태·실행 엔진·verifies·failure를 담고 errors는 비어 있다",
        "docs/usage.md#salus-단위-테스트-실행하기", ("test", "--json", "suite.sal"), 1,
        '{"salusTests":1,"engines":"mir","engine_sets":["mir"],"without_ast":3,"cases":[{"file":"suite.sal","name":"halves_even","line":10,"column":4,'
        '"status":"passed","engines":["mir"],"verifies":["REQ-HALF"]},{"file":"suite.sal","name":"halves_odd","line":15,"column":4,'
        '"status":"failed","engines":["mir"],"failure":{"line":16,"column":5,"code":"E_RUNTIME","message":"assertion failed"}},'
        '{"file":"suite.sal","name":"returns_code","line":20,"column":4,"status":"failed","engines":["mir"],"failure":{"line":20,'
        '"column":4,"code":"E_TEST_RESULT","message":"test returned a nonzero i32"}}],"errors":[]}\n', "",
        ("suite.sal",)),
    Cli("test-directive-plain-no-cxx", "기본 salus test는 다중 엔진 지시어 파일에서 MIR만 실행해 C++ 드라이버 없이 통과한다",
        "docs/usage.md#salus-단위-테스트-실행하기", ("test", "e2.sal"), 0,
        "passed only (e2.sal:4)\n1 passed, 0 failed, 0 errors\n", "",
        ("e2.sal",), env=(("SALUS_CLANGXX", "$DIR/missing-clangxx"), ("PATH", ""))),
    Cli("test-directive-both-json", "--engines=both JSON은 실제로 실행한 mir,native 엔진 집합과 without_ast를 보고한다",
        "docs/usage.md#salus-단위-테스트-실행하기", ("test", "--engines=both", "--json", "e2.sal"), 0,
        '{"salusTests":1,"engines":"mir,native","engine_sets":["mir,native"],"without_ast":1,"cases":[{"file":"e2.sal",'
        '"name":"only","line":4,"column":4,"status":"passed","engines":["mir","native"]}],"errors":[]}\n', "",
        ("e2.sal",)),
    Cli("test-directive-unsupported-text", "지시어로 제외된 테스트는 E_TEST_NONE 대신 unsupported로 보고하고 실행된 사례가 없으면 1이다",
        "docs/usage.md#salus-단위-테스트-실행하기", ("test", "--engines=ast", "e2.sal"), 1,
        "unsupported only (e2.sal:4) [not supported on engine ast (directive allows mir, native)]\n"
        "0 passed, 0 failed, 1 unsupported, 0 errors\n", "", ("e2.sal",)),
    Cli("test-directive-unsupported-json", "지시어로 제외된 테스트 JSON은 engines none과 unsupported 사유를 담고 errors가 비어 있다",
        "docs/usage.md#salus-단위-테스트-실행하기", ("test", "--json", "--engines=ast", "e2.sal"), 1,
        '{"salusTests":1,"engines":"none","engine_sets":[],"without_ast":0,"cases":[{"file":"e2.sal","name":"only",'
        '"line":4,"column":4,"status":"unsupported","engines":[],"reason":"not supported on engine ast (directive allows mir, native)"}],'
        '"errors":[]}\n', "", ("e2.sal",)),
    Cli("test-directive-mixed-directory", "혼합 디렉터리에서 다른 사례가 통과하면 unsupported 사례가 있어도 종료 코드 0이다",
        "docs/usage.md#salus-단위-테스트-실행하기", ("test", "--engines=ast", "mix"), 0,
        "unsupported only (mix/e2.sal:4) [not supported on engine ast (directive allows mir, native)]\n"
        "passed checks_one (mix/ok.sal:14)\n1 passed, 0 failed, 1 unsupported, 0 errors\n", "",
        ("mix/ok.sal", "mix/e2.sal")),
    Cli("test-list", "--list는 실행하지 않고 'listed' 줄만 쓰며 요약 줄이 없다", "docs/usage.md#salus-단위-테스트-실행하기",
        ("test", "--list", "suite.sal"), 0,
        "listed halves_even (suite.sal:10)\nlisted halves_odd (suite.sal:15)\nlisted returns_code (suite.sal:20)\n", "",
        ("suite.sal",)),
    Cli("test-list-verifies", "--verifies는 그 ID를 검증하는 테스트만 고른다", "docs/usage.md#요구사항과-테스트-연결-검사하기",
        ("test", "--list", "--verifies", "REQ-HALF", "suite.sal"), 0, "listed halves_even (suite.sal:10)\n", "",
        ("suite.sal",)),
    Cli("test-list-empty", "목록 조회는 빈 목록도 0이다", "docs/usage.md#salus-단위-테스트-실행하기",
        ("test", "--list", "empty.sal"), 0, "", "", ("empty.sal",)),
    Cli("test-default-directory", "경로를 생략하면 현재 디렉터리를 정렬한 순서로 재귀 검사하고 './'를 붙인다",
        "docs/usage.md#salus-단위-테스트-실행하기", ("test", "--list"), 0,
        "listed checks_one (./ok.sal:14)\nlisted checks_one (./sub/inner.sal:14)\n", "", ("ok.sal", "sub/inner.sal")),
    Cli("test-directory-target", "디렉터리를 주면 그 아래 소스를 실행한다", "docs/usage.md#salus-단위-테스트-실행하기",
        ("test", "sub"), 0, "passed checks_one (sub/inner.sal:14)\n1 passed, 0 failed, 0 errors\n", "",
        ("sub/inner.sal",)),
    Cli("test-both-pass", "--engines=both는 세 엔진의 결과가 같으면 통과다", "docs/usage.md#salus-단위-테스트-실행하기",
        ("test", "--engines=both", "ok.sal"), 0, "passed checks_one (ok.sal:14)\n1 passed, 0 failed, 0 errors\n", "",
        ("ok.sal",)),
    Cli("test-project-entry", "--project는 범위를 넓히지 않고 주어진 entry만 실행한다", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("test", "--project", "bare.salproj", "ok.sal"), 0, "passed checks_one (ok.sal:14)\n1 passed, 0 failed, 0 errors\n",
        "", ("bare.salproj", "ok.sal")),
    Cli("test-project-checks", "--project의 checks 디렉터리도 받는다", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("test", "--project", "proj/p.salproj", "proj/checks"), 0,
        "passed checks_one (proj/checks/c.sal:14)\n1 passed, 0 failed, 0 errors\n", "",
        ("proj/p.salproj", "proj/main.sal", "proj/checks/c.sal")),
    Cli("E_TEST_NONE-filter", "--filter의 이름이 없으면 E_TEST_NONE과 1이다", f"{TEST_CPP}:304",
        ("test", "--filter", "nothere", "ok.sal"), 1, "0 passed, 0 failed, 1 errors\n",
        "ok.sal:1:1: [E_TEST_NONE] test not found: nothere\n", ("ok.sal",)),
    Cli("E_TEST_NONE-verifies", "--verifies에 맞는 테스트가 없다", f"{TEST_CPP}:306",
        ("test", "--verifies", "REQ-NONE", "ok.sal"), 1, "0 passed, 0 failed, 1 errors\n",
        "ok.sal:1:1: [E_TEST_NONE] no selected test verifies REQ-NONE\n", ("ok.sal",)),
    Cli("E_TEST_NONE-test-id", "--test-id에 맞는 테스트가 없다", f"{TEST_CPP}:1318",
        ("test", "--test-id", "UT-404", "ok.sal"), 1, "0 passed, 0 failed, 1 errors\n",
        "ok.sal:1:1: [E_TEST_NONE] no selected test has test ID UT-404\n", ("ok.sal",)),
    Cli("E_TEST_NONE-empty", "#[test]가 없는 범위", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("test", "empty.sal"), 1, "0 passed, 0 failed, 1 errors\n",
        "empty.sal:1:1: [E_TEST_NONE] no #[test] functions found\n", ("empty.sal",)),
    Cli("test-source-diagnostic", "소스의 정적 진단은 보고서의 오류로 세고 1이다", "docs/usage.md#salus-단위-테스트-실행하기",
        ("test", "bad.sal"), 1, "0 passed, 0 failed, 1 errors\n",
        "bad.sal:4:5: [E_NAME] unknown function `absent`; define it with `fn absent(...)` or check the spelling\n",
        ("bad.sal",)),
    Cli("E_TEST_TOOL-unreadable", "읽지 못한 시험 소스는 E_TEST_TOOL과 2다", f"{TEST_CPP}:187",
        ("test", "missing.sal"), 2, "0 passed, 0 failed, 1 errors\n",
        "missing.sal:1:1: [E_TEST_TOOL] cannot read test source\n"),
    Cli("E_TEST_INPUT-text", "결함 의심: E_TEST_INPUT 위치가 입력 파일(missing.txt)이 아니라 시험 대상 1:1이다",
        f"{TEST_CPP}:279", ("test", "--input", "missing.txt", "ok.sal"), 2, "0 passed, 0 failed, 1 errors\n",
        "ok.sal:1:1: [E_TEST_INPUT] cannot read the test input file\n", ("ok.sal",)),
    Cli("E_TEST_INPUT-json", "결함 의심: JSON의 file도 입력 파일이 아니라 시험 대상이다", f"{TEST_CPP}:279",
        ("test", "--json", "--input", "missing.txt", "ok.sal"), 2,
        '{"salusTests":1,"engines":"none","engine_sets":[],"without_ast":0,"cases":[],"errors":[{"file":"ok.sal","line":1,"column":1,'
        '"code":"E_TEST_INPUT","message":"cannot read the test input file"}]}\n', "", ("ok.sal",)),
    Cli("test-filter-option-name", "--filter 값이 '-'로 시작하면 이름이 아니다", f"{TEST_CPP}:39",
        ("test", "--filter", "-x", "ok.sal"), 2, "", "salus test: --filter needs an exact test name\n", ("ok.sal",)),
    Cli("test-filter-empty", "빈 --filter 값", f"{TEST_CPP}:39",
        ("test", "--filter", "", "ok.sal"), 2, "", "salus test: --filter needs an exact test name\n", ("ok.sal",)),
    Cli("test-verifies-invalid", "--verifies 값은 추적 ID 문법을 따른다", "docs/usage.md#요구사항과-테스트-연결-검사하기",
        ("test", "--verifies", "bad id", "ok.sal"), 2, "", "salus test: --verifies needs an exact trace ID\n", ("ok.sal",)),
    Cli("test-id-invalid", "--test-id 값은 추적 ID 문법을 따른다", "docs/usage.md#요구사항과-테스트-연결-검사하기",
        ("test", "--test-id", "bad id", "ok.sal"), 2, "", "salus test: --test-id needs an exact trace ID\n", ("ok.sal",)),
    Cli("test-project-not-manifest", "test --project에는 .salproj만 받는다", f"{TEST_CPP}:48",
        ("test", "--project", "ok.sal", "ok.sal"), 2, "", "salus test: --project expects a .salproj file\n", ("ok.sal",)),
    Cli("test-engines-unknown", "--engines=값은 넷 중 하나다", f"{TEST_CPP}:52",
        ("test", "--engines=js", "ok.sal"), 2, "", "salus test: --engines expects ast, mir, native or both\n", ("ok.sal",)),
    Cli("test-engines-repeated", "--engines 반복은 일반 옵션 오류다", f"{TEST_CPP}:57",
        ("test", "--engines=mir", "--engines=ast", "ok.sal"), 2, "",
        "salus test: invalid test option or extra path; see salus --help\n", ("ok.sal",)),
    Cli("test-option-unknown", "모르는 test 옵션", f"{TEST_CPP}:57",
        ("test", "--bogus"), 2, "", "salus test: invalid test option or extra path; see salus --help\n"),
    Cli("test-two-targets", "대상 경로는 하나다", f"{TEST_CPP}:57",
        ("test", "a.sal", "b.sal"), 2, "", "salus test: invalid test option or extra path; see salus --help\n"),
    Cli("test-project-with-manifest-target", "--project와 .salproj 대상을 함께 주지 않는다", f"{TEST_CPP}:345",
        ("test", "--project", "app.salproj", "app.salproj"), 2, "",
        "salus test: --project cannot be combined with a .salproj target\n", ("app.salproj",)),
    Cli("test-project-outside", "프로젝트 밖의 대상은 진단 코드 없이 사용법 오류 2다", "spec/diagnostics.md#프로젝트-파일과-검증-진단",
        ("test", "--project", "proj/p.salproj", "ok.sal"), 2, "",
        "salus test: test target is neither the project entry nor inside its checks\n",
        ("proj/p.salproj", "proj/main.sal", "proj/checks/c.sal", "ok.sal")),
)

# 네이티브 링크 단계만 관측을 바꾼다. 실패 위치는 테스트 함수 이름이다.
DIFF_ENV = (("SALUS_CLANGXX", "$DIR/relink"),)
DIFF_CASES = (
    Cli("E_TEST_DIFF-both", "both에서 네이티브만 다른 출력·감사를 내면 E_TEST_DIFF와 1이다",
        "docs/usage.md#salus-단위-테스트-실행하기", ("test", "--engines=both", "diff.sal"), 1,
        "failed prints (diff.sal:4)\nfailed audits (diff.sal:9)\npassed same (diff.sal:14)\n1 passed, 2 failed, 0 errors\n",
        "diff.sal:4:4: [E_TEST_DIFF] MIR and native differ in standard output\n"
        "diff.sal:9:4: [E_TEST_DIFF] MIR and native differ in audit, diagnostic or return value\n",
        ("diff.sal", "relink"), env=DIFF_ENV),
    Cli("E_TEST_DIFF-native-alone", "native 하나만 실행하면 비교 대상이 없어 통과다", f"{TEST_CPP}:153",
        ("test", "--engines=native", "diff.sal"), 0,
        "passed prints (diff.sal:4)\npassed audits (diff.sal:9)\npassed same (diff.sal:14)\n3 passed, 0 failed, 0 errors\n",
        "", ("diff.sal", "relink"), env=DIFF_ENV),
)

# ----- salus trace -----------------------------------------------------------------------------

TRACE_CASES = (
    Cli("trace-text", "ID 줄 '[종류]', 구현·테스트 줄 '파일:행:열 이름', 요약 줄", "docs/usage.md#요구사항과-테스트-연결-검사하기",
        ("trace", "ok.sal"), 0,
        "REQ-ONE [requirement]\n  implementation ok.sal:4:4 one\n  test ok.sal:14:4 checks_one\n"
        "1 IDs, 0 issues (static links)\n", "", ("ok.sal",)),
    Cli("trace-text-issues", "E_TRACE_PUBLIC·E_TRACE_CONFLICT(종류, 위해)·E_TRACE_TEST·E_TRACE_IMPLEMENTATION은 stderr, "
        "위험 통제 행은 hazard를 붙인다", "docs/usage.md#요구사항과-테스트-연결-검사하기", ("trace", "links.sal"), 1,
        "RC-H [risk_control, hazard=HZ-A]\n  implementation links.sal:14:4 first\n  implementation links.sal:17:4 second\n"
        "REQ-K [requirement]\n  implementation links.sal:8:4 as_req\n  implementation links.sal:11:4 as_control\n"
        "REQ-ORPHAN [unresolved]\n  test links.sal:21:4 orphan\n3 IDs, 6 issues (static links)\n",
        "links.sal:3:11: [E_TRACE_PUBLIC] exported function has no #[req]: open\n"
        "links.sal:17:4: [E_TRACE_CONFLICT] RC-H expects hazard HZ-A, found HZ-B\n"
        "links.sal:14:4: [E_TRACE_TEST] no verification test for RC-H\n"
        "links.sal:11:4: [E_TRACE_CONFLICT] REQ-K expects requirement, found risk_control\n"
        "links.sal:8:4: [E_TRACE_TEST] no verification test for REQ-K\n"
        "links.sal:21:4: [E_TRACE_IMPLEMENTATION] no implementation for REQ-ORPHAN\n", ("links.sal",)),
    Cli("trace-json-issues", "JSON의 rows와 errors(id 포함)", "docs/usage.md#요구사항과-테스트-연결-검사하기",
        ("trace", "--json", "links.sal"), 1,
        '{"salusTrace":1,"allInputsChecked":true,"rows":['
        '{"id":"RC-H","kind":"risk_control","hazard":"HZ-A","implementations":['
        '{"file":"links.sal","name":"first","line":14,"column":4,"kind":"risk_control","hazard":"HZ-A"},'
        '{"file":"links.sal","name":"second","line":17,"column":4,"kind":"risk_control","hazard":"HZ-B"}],"tests":[]},'
        '{"id":"REQ-K","kind":"requirement","implementations":['
        '{"file":"links.sal","name":"as_req","line":8,"column":4,"kind":"requirement"},'
        '{"file":"links.sal","name":"as_control","line":11,"column":4,"kind":"risk_control","hazard":"HZ-A"}],"tests":[]},'
        '{"id":"REQ-ORPHAN","kind":"unresolved","implementations":[],'
        '"tests":[{"file":"links.sal","name":"orphan","line":21,"column":4}]}],"errors":['
        '{"file":"links.sal","name":"open","line":3,"column":11,"code":"E_TRACE_PUBLIC",'
        '"message":"exported function has no #[req]: open"},'
        '{"file":"links.sal","name":"second","line":17,"column":4,"code":"E_TRACE_CONFLICT",'
        '"message":"RC-H expects hazard HZ-A, found HZ-B","id":"RC-H"},'
        '{"file":"links.sal","name":"first","line":14,"column":4,"code":"E_TRACE_TEST",'
        '"message":"no verification test for RC-H","id":"RC-H"},'
        '{"file":"links.sal","name":"as_control","line":11,"column":4,"code":"E_TRACE_CONFLICT",'
        '"message":"REQ-K expects requirement, found risk_control","id":"REQ-K"},'
        '{"file":"links.sal","name":"as_req","line":8,"column":4,"code":"E_TRACE_TEST",'
        '"message":"no verification test for REQ-K","id":"REQ-K"},'
        '{"file":"links.sal","name":"orphan","line":21,"column":4,"code":"E_TRACE_IMPLEMENTATION",'
        '"message":"no implementation for REQ-ORPHAN","id":"REQ-ORPHAN"}]}\n', "", ("links.sal",)),
    Cli("trace-requirements-missing-id", "목록에만 있는 ID는 목록 행에서 E_TRACE_IMPLEMENTATION·E_TRACE_TEST와 1이다",
        "docs/usage.md#요구사항과-테스트-연결-검사하기", ("trace", "--requirements", "ids.txt", "ok.sal"), 1,
        "REQ-MISSING [requirement]\nREQ-ONE [requirement]\n  implementation ok.sal:4:4 one\n  test ok.sal:14:4 checks_one\n"
        "2 IDs, 2 issues (static links)\n",
        "ids.txt:2:1: [E_TRACE_IMPLEMENTATION] no implementation for REQ-MISSING\n"
        "ids.txt:2:1: [E_TRACE_TEST] no verification test for REQ-MISSING\n", ("ok.sal", "ids.txt")),
    Cli("E_TRACE_INVENTORY", "ID가 아닌 목록 행은 E_TRACE_INVENTORY와 1이다", f"{TRACE_CPP}:83",
        ("trace", "--requirements", "bad-ids.txt", "ok.sal"), 1,
        "REQ-ONE [requirement]\n  implementation ok.sal:4:4 one\n  test ok.sal:14:4 checks_one\n1 IDs, 1 issues (static links)\n",
        "bad-ids.txt:2:1: [E_TRACE_INVENTORY] expected one trace ID per nonblank line\n", ("ok.sal", "bad-ids.txt")),
    Cli("E_TRACE_EMPTY", "ID가 하나도 없으면 대상 1:1에 E_TRACE_EMPTY와 1이다", f"{TRACE_CPP}:94",
        ("trace", "empty.sal"), 1, "0 IDs, 1 issues (static links)\n",
        "empty.sal:1:1: [E_TRACE_EMPTY] no trace IDs found in the selected sources or inventory\n", ("empty.sal",)),
    Cli("trace-source-diagnostic", "소스의 정적 진단도 추적 문제로 세고 1이다", "docs/usage.md#요구사항과-테스트-연결-검사하기",
        ("trace", "bad.sal"), 1, "0 IDs, 1 issues (static links)\n",
        "bad.sal:4:5: [E_NAME] unknown function `absent`; define it with `fn absent(...)` or check the spelling\n",
        ("bad.sal",)),
    Cli("E_TRACE_IO-source", "읽지 못한 소스는 E_TRACE_IO와 2다", "docs/usage.md#요구사항과-테스트-연결-검사하기",
        ("trace", "missing.sal"), 2, "0 IDs, 1 issues (static links)\n",
        "missing.sal:1:1: [E_TRACE_IO] cannot read the Salus source file\n"),
    Cli("E_TRACE_IO-inventory", "읽지 못한 목록도 E_TRACE_IO와 2이고 소스의 행은 그대로 쓴다", f"{TRACE_CPP}:71",
        ("trace", "--requirements", "missing.txt", "ok.sal"), 2,
        "REQ-ONE [requirement]\n  implementation ok.sal:4:4 one\n  test ok.sal:14:4 checks_one\n1 IDs, 1 issues (static links)\n",
        "missing.txt:1:1: [E_TRACE_IO] cannot read the requirements inventory\n", ("ok.sal",)),
    Cli("trace-json-project-io", "JSON의 선언 파일 오류는 allInputsChecked:false다", f"{TRACE_CPP}:192",
        ("trace", "--json", "missing.salproj"), 2,
        '{"salusTrace":1,"allInputsChecked":false,"rows":[],"errors":[{"file":"missing.salproj","name":"","line":1,'
        '"column":1,"code":"E_PROJECT_IO","message":"cannot read the project manifest"}]}\n', ""),
    Cli("trace-option-unknown", "모르는 trace 옵션", f"{TRACE_CPP}:180",
        ("trace", "--bogus"), 2, "", "salus trace: invalid option or extra path; see salus --help\n"),
    Cli("trace-two-targets", "trace 대상 경로는 하나다", f"{TRACE_CPP}:180",
        ("trace", "a.sal", "b.sal"), 2, "", "salus trace: invalid option or extra path; see salus --help\n"),
    Cli("trace-empty-target", "빈 문자열 경로", f"{TRACE_CPP}:179",
        ("trace", ""), 2, "", "salus trace: invalid option or extra path; see salus --help\n"),
    Cli("trace-impact-without-range", "--impact 뒤에 범위가 없다", f"{TRACE_CPP}:177",
        ("trace", "--impact"), 2, "", "salus trace: invalid option or extra path; see salus --help\n"),
    Cli("trace-impact-option-as-range", "--impact의 범위가 '-'로 시작하면 받지 않는다", f"{TRACE_CPP}:177",
        ("trace", "--impact", "--json"), 2, "", "salus trace: invalid option or extra path; see salus --help\n"),
    Cli("trace-requirements-without-file", "--requirements 뒤에 파일이 없다", f"{TRACE_CPP}:178",
        ("trace", "--requirements"), 2, "", "salus trace: invalid option or extra path; see salus --help\n"),
    Cli("trace-impact-and-requirements", "--impact와 --requirements는 하나만 고른다", f"{TRACE_CPP}:199",
        ("trace", "--impact", "HEAD", "--requirements", "ids.txt"), 2, "",
        "salus trace: select either --impact or --requirements\n", ("ids.txt",)),
    Cli("trace-impact-and-evidence", "--impact와 --evidence는 하나만 고른다", "docs/usage.md#요구사항과-테스트-연결-검사하기",
        ("trace", "--impact", "HEAD", "--evidence", "ev-bad.json"), 2, "",
        "salus trace: select either --impact or --evidence\n", ("ev-bad.json",)),
    Cli("trace-evidence-without-file", "--evidence 뒤에 파일이 없다", "docs/usage.md#요구사항과-테스트-연결-검사하기",
        ("trace", "--evidence"), 2, "", "salus trace: invalid option or extra path; see salus --help\n"),
    Cli("E_TRACE_IO-evidence", "읽지 못한 외부 증적은 E_TRACE_IO와 2다", "docs/usage.md#요구사항과-테스트-연결-검사하기",
        ("trace", "--evidence", "missing.json", "ok.sal"), 2,
        "REQ-ONE [requirement]\n  implementation ok.sal:4:4 one\n  test ok.sal:14:4 checks_one\n"
        "1 IDs, 1 issues (static links, 0 evidence)\n",
        "missing.json:1:1: [E_TRACE_IO] cannot read the evidence report\n", ("ok.sal",)),
    Cli("E_TRACE_DUPLICATE_TEST_ID", "중복된 #[test(\"ID\")]는 E_TRACE_DUPLICATE_TEST_ID와 1이다",
        "spec/diagnostics.md#프로젝트-파일과-검증-진단", ("trace", "dup_test_id.sal"), 1,
        "R1 [requirement]\n  implementation dup_test_id.sal:4:4 f\n  test [UT-1] dup_test_id.sal:8:4 a\n"
        "  test [UT-1] dup_test_id.sal:12:4 b\n1 IDs, 1 issues (static links)\n",
        "dup_test_id.sal:12:4: [E_TRACE_DUPLICATE_TEST_ID] duplicate test ID: UT-1\n", ("dup_test_id.sal",)),
    Cli("E_TRACE_EVIDENCE", "잘못된 JSON 증적은 E_TRACE_EVIDENCE와 1이다",
        "spec/diagnostics.md#프로젝트-파일과-검증-진단", ("trace", "--evidence", "ev-bad.json", "ok.sal"), 1,
        "REQ-ONE [requirement]\n  implementation ok.sal:4:4 one\n  test ok.sal:14:4 checks_one\n"
        "1 IDs, 1 issues (static links, 0 evidence)\n",
        "ev-bad.json:1:2: [E_TRACE_EVIDENCE] expected JSON string\n", ("ok.sal", "ev-bad.json")),
    Cli("E_TRACE_EVIDENCE_UNKNOWN_ID", "미등록 ID를 검증하는 증적은 E_TRACE_EVIDENCE_UNKNOWN_ID와 1이다",
        "spec/diagnostics.md#프로젝트-파일과-검증-진단", ("trace", "--evidence", "ev-unknown.json", "ok.sal"), 1,
        "REQ-ONE [requirement]\n  implementation ok.sal:4:4 one\n  test ok.sal:14:4 checks_one\n"
        "1 IDs, 1 issues (static links, 1 evidence)\n",
        "ev-unknown.json:1:47: [E_TRACE_EVIDENCE_UNKNOWN_ID] unknown trace ID in evidence: REQ-UNKNOWN\n",
        ("ok.sal", "ev-unknown.json")),
    Cli("E_TRACE_EVIDENCE_FAILED", "passed가 아닌 증적은 E_TRACE_EVIDENCE_FAILED와 1이다",
        "spec/diagnostics.md#프로젝트-파일과-검증-진단", ("trace", "--evidence", "ev-failed.json", "ok.sal"), 1,
        "REQ-ONE [requirement]\n  implementation ok.sal:4:4 one\n  test ok.sal:14:4 checks_one\n"
        "  evidence [E2E-2] failed smoke f2\n1 IDs, 1 issues (static links, 1 evidence)\n",
        "ev-failed.json:1:47: [E_TRACE_EVIDENCE_FAILED] external evidence E2E-2 did not pass (status=failed)\n",
        ("ok.sal", "ev-failed.json")),
)

# ----- salus repl ------------------------------------------------------------------------------
# 표준 입력이 터미널이 아니면 배너와 프롬프트를 쓰지 않는다. 명령의 응답과 도움말은 stderr, 값은 stdout이다.

REPL_HELP = (":help            show commands\n"
             ":type EXPR       show the type without evaluating the expression\n"
             ":own NAME        inspect the binding's ownership\n"
             ":trace on|off    toggle scheduler events\n"
             ":load PATH       load a Salus module into a fresh scope\n"
             ":reset           clear bindings and keep the loaded module\n"
             ":{ ... :}        enter one cell on multiple lines\n"
             ":quit            leave the REPL (EOF also quits)\n")
REPL_USAGE = "usage: salus repl [--input FILE] [MODULE.sal]\n"
REPL_CASES = (
    Cli("repl-help", ":help는 명령 목록을 stderr에 쓴다", "docs/usage.md#대화형-인터프리터에서-함수-시험하기",
        ("repl",), 0, "", REPL_HELP, stdin=":help\n"),
    Cli("repl-invalid-commands", "모르는 명령, 인수가 붙은 :help, 인수 없는 :type은 같은 안내를 쓰고 세션을 이어 간다",
        "compiler/prototype/repl.cpp:156", ("repl",), 0, "",
        "invalid command or arguments; type :help for commands\n" * 3, stdin=":bogus\n:help extra\n:type\n"),
    Cli("repl-module-and-quit", "모듈 함수를 평가하고 :type을 보인 뒤 :quit 이후 입력은 읽지 않는다",
        "docs/usage.md#대화형-인터프리터에서-함수-시험하기", ("repl", "calc.sal"), 0, "8\ni32\n", "",
        ("calc.sal",), stdin="twice(4)\n:type twice(1)\n:quit\nnot reached\n"),
    Cli("repl-multiline", ":{ … :}는 여러 줄을 한 셀로 평가한다", "docs/usage.md#대화형-인터프리터에서-함수-시험하기",
        ("repl",), 0, "3\n", "", stdin=":{\n1 +\n2\n:}\n"),
    Cli("repl-unterminated-multiline", "닫지 않은 여러 줄 셀은 EOF에서 버리고 알린다", "compiler/prototype/repl.cpp:110",
        ("repl",), 0, "", "unterminated multiline cell discarded\n", stdin=":{\n1 +\n"),
    Cli("repl-load-unreadable", ":load가 읽지 못하면 이전 세션을 유지한다", "docs/usage.md#대화형-인터프리터에서-함수-시험하기",
        ("repl",), 0, "", "cannot read module file; previous session kept\n", stdin=":load missing.sal\n"),
    Cli("repl-input-masked", "--input의 줄을 읽은 문자열 결과는 가린다", "docs/usage.md#대화형-인터프리터에서-함수-시험하기",
        ("repl", "--input", "in.txt"), 0, "<masked>\n", "", ("in.txt",), stdin="io::read_line()\n"),
    Cli("repl-usage-option", "모르는 repl 옵션은 repl 전용 사용법 한 줄과 2다", "compiler/prototype/repl.cpp:67",
        ("repl", "--bogus"), 2, "", REPL_USAGE),
    Cli("repl-usage-two-modules", "모듈은 하나다", "compiler/prototype/repl.cpp:37",
        ("repl", "a.sal", "b.sal"), 2, "", REPL_USAGE),
    Cli("repl-usage-input-without-file", "--input 뒤에 파일이 없다", "compiler/prototype/repl.cpp:35",
        ("repl", "--input"), 2, "", REPL_USAGE),
    Cli("repl-usage-input-repeated", "--input 반복", "compiler/prototype/repl.cpp:35",
        ("repl", "--input", "a.txt", "--input", "b.txt"), 2, "", REPL_USAGE),
    Cli("repl-usage-empty-module", "빈 모듈 경로", "compiler/prototype/repl.cpp:37",
        ("repl", ""), 2, "", REPL_USAGE),
    Cli("repl-input-unreadable", "열 수 없는 --input은 2다", "compiler/prototype/repl.cpp:73",
        ("repl", "--input", "missing.txt"), 2, "", "salus repl: cannot open program input file\n"),
    Cli("repl-module-unreadable", "읽을 수 없는 모듈은 2다", "compiler/prototype/repl.cpp:79",
        ("repl", "missing.sal"), 2, "", "salus repl: cannot read module file\n"),
    Cli("repl-module-diagnostic", "모듈 진단은 경로를 감추고 'module' 위치와 범주만 보이며 1이다",
        "compiler/prototype/repl.cpp:46", ("repl", "bad.sal"), 1, "", "module:4:5: [E_NAME] unknown or duplicate name\n",
        ("bad.sal",)),
)

# ----- trace --impact (Git) --------------------------------------------------------------------
# 저장소 repo/의 이력: $C1 lib.sal 추가, $C2 a()의 본문 변경, $C3 E_NAME이 있는 bad.sal 추가(main).
# lone은 공통 조상이 없는 가지, x와 y는 $C1에서 갈라져 서로를 병합한 교차 병합 가지다.
# 작업 사본에는 커밋하지 않은 untracked.sal이 있다. outside/는 Git 작업 트리 밖이다.
# 저장소를 만들 때와 salus가 Git을 부를 때 모두 사용자의 Git 설정을 읽지 않고, 사례 디렉터리 위로 저장소를 찾지 않는다.
# 부모의 GIT_* 변수는 check_cases가 모두 지운다(git_free_environ). 아래는 그 위에 더하는 값이다.
# HOME·XDG_CONFIG_HOME은 GIT_CONFIG_GLOBAL을 모르는 Git(2.32 미만)도 ~/.gitconfig와 ~/.config/git을 읽지 않게 한다.
GIT_ENV = (("GIT_CONFIG_GLOBAL", os.devnull), ("GIT_CONFIG_SYSTEM", os.devnull), ("GIT_CONFIG_NOSYSTEM", "1"),
           ("GIT_CEILING_DIRECTORIES", "$DIR"), ("HOME", "$DIR/home"), ("XDG_CONFIG_HOME", "$DIR/home/.config"))

LIB = '''module lib;

#[req("REQ-A")]
fn a() -> i32 {
    1
}

#[test]
#[verifies("REQ-A")]
fn checks_a() {
    assert(a() == 1);
}
'''
IMPACT_CASES = (
    Cli("impact-initial", "최초 커밋은 빈 트리와 비교하고 '(initial)'로 시작한다", "docs/usage.md#커밋-사이의-변경-영향-분석하기",
        ("trace", "--impact", "$C1", "repo"), 0,
        "(initial) -> $C1\nadded lib.sal:4:4 a [REQ-A]\nadded lib.sal:10:4 checks_a [REQ-A]\n"
        "id REQ-A [absent -> requirement linked test]\nretest lib.sal:10:4 checks_a\n"
        "2 changed functions, 1 ID, 1 test to rerun\n", ""),
    Cli("impact-modified", "두 점 범위의 본문 변경은 단수형 요약을 쓴다", "docs/usage.md#커밋-사이의-변경-영향-분석하기",
        ("trace", "--impact", "$C1..$C2", "repo/lib.sal"), 0,
        "$C1 -> $C2\nmodified lib.sal:4:4 a [REQ-A]\nid REQ-A [requirement linked test -> requirement linked test]\n"
        "retest lib.sal:10:4 checks_a\n1 changed function, 1 ID, 1 test to rerun\n", ""),
    Cli("impact-same", "같은 커밋끼리는 변경이 없다", "docs/usage.md#커밋-사이의-변경-영향-분석하기",
        ("trace", "--impact", "$C2..$C2", "repo"), 0,
        "$C2 -> $C2\n0 changed functions, 0 IDs, 0 tests to rerun\n", ""),
    Cli("impact-source-diagnostic", "검사를 통과하지 못한 커밋 소스는 '커밋 파일:행:열' 진단과 1이며 stdout이 비어 있다",
        "docs/usage.md#커밋-사이의-변경-영향-분석하기", ("trace", "--impact", "$C3", "repo"), 1, "",
        "$C3 bad.sal:4:5: [E_NAME] unknown function `absent`; define it with `fn absent(...)` or check the spelling\n"),
    Cli("E_IMPACT_GIT-unknown-revision", "없는 리비전", "docs/usage.md#커밋-사이의-변경-영향-분석하기",
        ("trace", "--impact", "NO-SUCH-REV", "repo"), 2, "",
        "repo:1:1: [E_IMPACT_GIT] cannot resolve the Git revision\n"),
    Cli("E_IMPACT_GIT-unknown-revision-json", "JSON은 base·head가 null이고 complete:false다", "compiler/prototype/cli_impact.cpp:263",
        ("trace", "--json", "--impact", "NO-SUCH-REV", "repo"), 2,
        '{"salusImpact":1,"base":null,"head":null,"complete":false,"changes":[],"ids":[],"retest":[],'
        '"errors":[{"revision":"","file":"repo","name":"","line":1,"column":1,"code":"E_IMPACT_GIT",'
        '"message":"cannot resolve the Git revision"}]}\n', ""),
    Cli("E_IMPACT_GIT-option-revision", "범위 끝이 '-'로 시작하면 Git에 넘기지 않는다", "compiler/prototype/git_history.cpp:85",
        ("trace", "--impact", "HEAD..-x", "repo"), 2, "", "repo:1:1: [E_IMPACT_GIT] expected a Git revision\n"),
    Cli("E_IMPACT_GIT-untracked", "커밋된 Salus 소스가 없는 경로", "docs/usage.md#커밋-사이의-변경-영향-분석하기",
        ("trace", "--impact", "HEAD", "repo/untracked.sal"), 2, "",
        "repo/untracked.sal:1:1: [E_IMPACT_GIT] no tracked Salus source in the selected path at either revision\n"),
    Cli("E_IMPACT_GIT-outside", "Git 작업 트리 밖의 경로", "docs/usage.md#커밋-사이의-변경-영향-분석하기",
        ("trace", "--impact", "HEAD", "outside"), 2, "",
        "outside:1:1: [E_IMPACT_GIT] the selected path must be in a Git worktree\n"),
    Cli("E_IMPACT_GIT-no-ancestor", "세 점 범위에 공통 조상이 없다", "docs/usage.md#커밋-사이의-변경-영향-분석하기",
        ("trace", "--impact", "main...lone", "repo"), 2, "",
        "repo:1:1: [E_IMPACT_GIT] cannot find a common Git ancestor\n"),
    Cli("E_IMPACT_GIT-ambiguous-base", "공통 조상이 여러 개면 두 점 범위를 안내한다", "docs/usage.md#커밋-사이의-변경-영향-분석하기",
        ("trace", "--impact", "x...y", "repo"), 2, "",
        "repo:1:1: [E_IMPACT_GIT] ambiguous merge base, select an explicit BASE..TIP\n"),
)

# ----- 표 등록부 ---------------------------------------------------------------------------------
# 시험 메서드 이름 → 그 메서드가 실행하는 사례 표.
# tests/prototype/test_diagnostics_catalog.py의 위임 검사(BUNDLE_B)도 이 등록부의 사례에서 진단 코드를 모은다.
#   test_case_tables_are_registered  모듈의 Cli 사례 표는 모두 정확히 한 번 여기에 있고, 여기의 이름은 모두 unittest가
#                                    수집하는 시험 메서드다(새 TestLoader의 getTestCaseNames. -k 실행 필터를 받지 않는다).
#   row·exact·tearDown               실행 시점에 센다. 행마다 정확 대조를 한 번 했는지 그 행의 끝에서 보고, 시험 메서드가
#                                    끝나면 등록한 표의 행이 모두 차례대로 대조됐는지 본다. 메서드 본문을 지우거나 표를
#                                    건너뛰면 그 메서드가 실패한다.
SUITES = {
    "test_help_and_command_selection": (HELP_CASES,),
    "test_units_arguments": (UNITS_CASES,),
    "test_fmt_and_inspect_arguments": (FMT_CASES,),
    "test_check_arguments": (CHECK_CASES,),
    "test_run_build_debug_options": (RUN_CASES,),
    "test_exploration_bounds": (EXPLORE_CASES,),
    "test_project_and_verify": (PROJECT_CASES,),
    "test_unreadable_inputs": (IO_CASES,),
    "test_replay_arguments": (REPLAY_CASES,),
    "test_sources_arguments": (SOURCES_CASES,),
    "test_unit_test_runner": (TEST_CASES,),
    "test_engine_divergence": (DIFF_CASES,),
    "test_trace": (TRACE_CASES,),
    "test_repl": (REPL_CASES,),
    "test_impact": (IMPACT_CASES,),
}


def case_tables():
    """모듈 전역의 사례 표(비어 있지 않고 원소가 모두 Cli인 튜플)를 이름과 함께 돌려준다."""
    return {name: value for name, value in globals().items()
            if isinstance(value, tuple) and value and all(isinstance(item, Cli) for item in value)}


class CliContract(unittest.TestCase):
    maxDiff = None

    def setUp(self):
        self.compared, self.entered, self.verified = 0, 0, []  # 실행 계수(row·exact·tearDown)

    # ----- 실행 계수: 표의 각 행을 실제로 대조했는지 실행 시점에 센다 -----
    def tearDown(self):
        # 실패한 행이 있으면(failfast로 멈춘 경우 포함) 그 실패가 원인이므로 다시 세지 않는다. 행 밖에서 난 실패는
        # 이 검사가 한 번 더 셀 수 있다. 데코레이터로 건너뛴 시험(test_impact의 skipUnless)은 setUp·tearDown이 불리지 않는다.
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

    def call(self, root, argv, stdin, env):
        if stdin == STDIN_IS_DIRECTORY:
            source = os.open(root, os.O_RDONLY)
            self.addCleanup(os.close, source)
            feed = {"stdin": source}
        else:
            feed = {"input": stdin.encode("utf-8")}
        r = subprocess.run([str(BINARY), *argv], cwd=root, env=env, capture_output=True, timeout=120, **feed)
        return r.returncode, r.stdout.decode("utf-8"), r.stderr.decode("utf-8")

    def check_cases(self, setup=None, harness_env=()):
        """등록부가 이 시험 메서드에 준 표를 모두 실행한다. 행마다 정확 대조 한 번이다."""
        for case in (case for table in SUITES[self._testMethodName] for case in table):
            with self.row(case, 1):
                with tempfile.TemporaryDirectory(prefix="salus cli ") as scratch:
                    root = Path(os.path.realpath(scratch))
                    for name in case.files:
                        path = root / name
                        path.parent.mkdir(parents=True, exist_ok=True)
                        path.write_text(FIXTURES[name], encoding="utf-8")
                        if name in EXECUTABLE:
                            path.chmod(0o755)
                    places = {"$DIR": str(root), "$JSON_DIR": json_text(str(root)), "$USAGE": USAGE}
                    expand = lambda text: _expand(text, places)
                    # 기록 키는 사례 디렉터리 아래에 둔다. 사용자의 키와 홈 디렉터리를 쓰지 않는다.
                    env = dict(git_free_environ(), XDG_STATE_HOME=str(root / "state"))
                    if os.environ.get("SALUS_CLANGXX"):  # 작업 디렉터리를 바꿔도 호출자가 고른 드라이버를 쓴다.
                        env["SALUS_CLANGXX"] = LINK_DRIVER
                    env.update((key, expand(value)) for key, value in harness_env + case.env)
                    if setup:
                        places.update(setup(root, env))
                    for step in case.prepare:
                        self.assertEqual(self.call(root, step, "", env)[0], 0, step)
                    argv = [expand(a) for a in case.argv]
                    got = self.call(root, argv, case.stdin, env)
                    self.exact(got, (case.status, expand(case.stdout), expand(case.stderr)))

    # 사례 표는 SUITES에 적고, 각 메서드는 check_cases로 자기 이름에 등록된 표만 실행한다.
    def test_help_and_command_selection(self):
        self.check_cases()

    def test_units_arguments(self):
        self.check_cases()

    def test_fmt_and_inspect_arguments(self):
        self.check_cases()

    def test_check_arguments(self):
        self.check_cases()

    def test_run_build_debug_options(self):
        self.check_cases()

    def test_exploration_bounds(self):
        self.check_cases()

    def test_project_and_verify(self):
        self.check_cases()

    def test_unreadable_inputs(self):
        self.check_cases()

    def test_replay_arguments(self):
        self.check_cases()

    def test_sources_arguments(self):
        self.check_cases()

    def test_unit_test_runner(self):
        self.check_cases()

    def test_engine_divergence(self):
        self.check_cases()

    def test_trace(self):
        self.check_cases()

    def test_repl(self):
        self.check_cases()

    @unittest.skipUnless(os.name == "posix" and shutil.which("git"), "trace --impact는 POSIX와 PATH의 Git이 필요하다")
    def test_impact(self):
        self.check_cases(setup=make_history, harness_env=GIT_ENV)

    # ----- 메타 시험 ---------------------------------------------------------------------------------

    def test_case_tables_are_registered(self):
        """정의만 하고 실행하지 않는 사례 표가 없다. 모듈의 Cli 사례 표는 SUITES에 정확히 한 번 등록되어 있고,
        SUITES의 모든 표는 모듈 전역 표이며, SUITES의 이름은 모두 이 클래스의 시험 메서드다."""
        tables = case_tables()
        self.assertTrue(tables)
        registered = [table for tables_of in SUITES.values() for table in tables_of]
        for name, table in tables.items():
            with self.subTest(name):
                self.assertEqual(sum(table is t for t in registered), 1, "SUITES에 정확히 한 번 등록한다")
        self.assertEqual(len(registered), len(tables), "SUITES에 모듈 전역 Cli 표가 아닌 것이 있다")
        self.assertLessEqual(set(SUITES), set(unittest.TestLoader().getTestCaseNames(type(self))),
                             "SUITES의 이름이 unittest가 수집하는 시험 메서드가 아니다")
        ids = [case.id for table in registered for case in table]
        self.assertEqual(sorted(ids), sorted(set(ids)), "사례 id가 겹친다")

    def test_json_expectations_escape_paths(self):
        """JSON 줄의 사례 디렉터리 경로는 $JSON_DIR로 적는다. 큰따옴표·역슬래시·제어 문자와 자리표시자 글자가 든 가짜
        경로로 바꿔도 기대 JSON 줄이 모두 JSON으로 읽혀야 한다($DIR을 원문 그대로 넣으면 여기서 실패한다)."""
        fake = '/r "q" \\ \x01 $USAGE'
        places = {"$DIR": fake, "$JSON_DIR": json_text(fake), "$USAGE": USAGE}
        rows = [case for table in SUITES.values() for t in table for case in t
                if any(line.startswith("{") for line in case.stdout.splitlines())]
        self.assertTrue(rows)
        for case in rows:
            with self.subTest(case.id):
                for line in _expand(case.stdout, places).splitlines():
                    if line.startswith("{"):
                        strings, stack = [], [json.loads(line)]
                        while stack:  # JSON 값 안의 문자열을 모두 모은다.
                            value = stack.pop()
                            if isinstance(value, dict):
                                stack += value.values()
                            elif isinstance(value, list):
                                stack += value
                            elif isinstance(value, str):
                                strings.append(value)
                        self.assertTrue(all(s.startswith(fake) for s in strings if '"q"' in s), "경로가 원래 값으로 돌아온다")


def git_free_environ():
    """부모 환경에서 GIT_로 시작하는 변수를 모두 뺀 사본이다.

    Git 훅이나 `git -c`·`git rebase --exec` 안에서 시험을 시작하면 GIT_DIR·GIT_WORK_TREE·GIT_INDEX_FILE·
    GIT_OBJECT_DIRECTORY·GIT_CONFIG_PARAMETERS 등이 설정되어 있다. `git -C repo`와 GIT_CEILING_DIRECTORIES는
    이렇게 명시된 저장소·인덱스를 막지 못하므로, 물려받으면 픽스처의 add·commit·checkout·rm과 salus가 부르는 Git이
    바깥 저장소에 작용한다. 이 시험의 어떤 사례도 GIT_ 변수에 기대지 않으므로 모든 사례에서 지운다."""
    return {key: value for key, value in os.environ.items() if not key.startswith("GIT_")}


def json_text(text):
    """JSON 문자열 값 안에 쓰는 형태다(바깥 따옴표 없음). salus는 큰따옴표와 역슬래시 앞에 역슬래시를 붙이고
    0x20 미만의 제어 문자와 DEL을 \\u00xx로 쓰며, 나머지 바이트(UTF-8 포함)는 그대로 둔다(compiler/prototype/editor_text.hpp:42)."""
    return "".join("\\" + c if c in '"\\' else f"\\u{ord(c):04x}" if ord(c) < 0x20 or ord(c) == 0x7F else c
                   for c in text)


def _expand(text, places):
    """원본 텍스트의 자리표시자만 한 번에 바꾼다. 넣은 값(경로, 사용법 본문, 커밋 ID) 안의 `$DIR`·`$USAGE` 같은 글자는
    다시 바꾸지 않는다. 이름이 겹치면 긴 이름을 먼저 맞춘다($JSON_DIR 안의 $DIR이 따로 맞지 않는다)."""
    pattern = "|".join(re.escape(key) for key in sorted(places, key=len, reverse=True))
    return re.sub(pattern, lambda match: places[match.group()], text)


def make_history(root, env):
    """IMPACT_CASES 머리 주석의 저장소를 만들고 커밋 ID 자리표시자를 돌려준다.

    env는 사례와 같은 Git 격리 환경이다(부모의 GIT_* 없음, 전역·시스템 설정 없음). 그 위에 훅·서명을 끄고
    템플릿 없이 저장소를 만들어, 사용자의 저장소별·설치별 설정이 커밋 과정에 끼어들지 않게 한다."""
    repo = root / "repo"
    repo.mkdir()
    (root / "outside").mkdir()
    # 저장소를 고르는 변수가 남아 있으면 아래 add·commit이 바깥 저장소에 작용하므로 시작 전에 멈춘다.
    leaked = {"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_OBJECT_DIRECTORY", "GIT_COMMON_DIR"} & set(env)
    if leaked:
        raise AssertionError(f"Git 저장소 선택 변수가 남아 있다: {sorted(leaked)}")
    env = dict(env, GIT_AUTHOR_NAME="Salus Test", GIT_AUTHOR_EMAIL="salus@example.invalid",
               GIT_COMMITTER_NAME="Salus Test", GIT_COMMITTER_EMAIL="salus@example.invalid")

    def git(*args):
        return subprocess.run(["git", "-C", str(repo), "-c", "core.hooksPath=/dev/null", "-c", "commit.gpgsign=false",
                               "-c", "tag.gpgsign=false", *args],
                              env=env, check=True, capture_output=True, text=True, timeout=30).stdout.strip()

    def commit(message, **files):
        for name, text in files.items():
            (repo / name.replace("__", ".")).write_text(text, encoding="utf-8")
        git("add", "-A")
        git("commit", "-qm", message)
        return git("rev-parse", "HEAD")

    git("init", "-q", "--template=", "-b", "main")
    c1 = commit("one", lib__sal=LIB)
    c2 = commit("two", lib__sal=LIB.replace("    1\n", "    0 + 1\n"))
    c3 = commit("three", bad__sal=BAD)
    git("checkout", "-q", "--orphan", "lone")
    git("rm", "-rqf", ".")
    commit("lone", x__sal="module x;\n")
    git("checkout", "-q", "-b", "x", c1)
    x1 = commit("x1", x1__sal="module x1;\n")
    git("checkout", "-q", "-b", "y", c1)
    y1 = commit("y1", y1__sal="module y1;\n")
    git("merge", "-q", "--no-edit", "--no-ff", x1)
    git("checkout", "-q", "x")
    git("merge", "-q", "--no-edit", "--no-ff", y1)
    git("checkout", "-q", "main")
    (repo / "untracked.sal").write_text("module untracked;\n", encoding="utf-8")
    return {"$C1": c1, "$C2": c2, "$C3": c3}


if __name__ == "__main__":
    # 첫 인수가 있는 파일이면 컴파일러 경로다. 그 밖의 인수(시험 이름·-k 등)는 unittest에 그대로 넘긴다. 첫 인수가 옵션이
    # 아니고 경로 구분자가 들었는데 파일이 아니면 시험 이름으로 넘기지 않고(unittest의 AttributeError 대신) 이유를 말하고 멈춘다.
    if len(sys.argv) > 1 and Path(sys.argv[1]).is_file():
        BINARY = Path(sys.argv.pop(1)).resolve()
    elif len(sys.argv) > 1 and not sys.argv[1].startswith("-") and "/" in sys.argv[1]:
        sys.exit(f"컴파일러 실행 파일이 아니다(없거나 디렉터리다): {sys.argv[1]}")
    unittest.main(verbosity=2)
