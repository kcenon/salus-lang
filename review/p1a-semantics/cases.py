"""시제품과 소형 모델 양쪽으로 전달할 고정된 소유권 항."""

from dataclasses import dataclass
from typing import Optional

CASES = {
    "argument-order": (("add", (("left", 7), ("right", 3))),),
    "move": (("own", "first"), ("move", "second", "first"), ("use", "second")),
    "use-after-move": (("own", "first"), ("move", "second", "first"), ("use", "first")),
    "normal-scope": (("own", "outer"), ("block", (("own", "first"), ("own", "last"))),
                     ("use", "outer")),
    "panic-scope": (("own", "outer"), ("block", (("own", "first"), ("own", "last"), ("panic",))),
                    ("use", "outer")),
}


# 새 공통 항의 타입 선언과 구문은 모델과 Salus 생성기가 함께 읽는다.

@dataclass(frozen=True)
class Function:
    name: str
    params: tuple
    result: Optional[str]
    body: tuple


@dataclass(frozen=True)
class CellProgram:
    functions: tuple
    main: tuple


def name(label):
    return ("name", label)


def cell(value):
    return ("cell", value)


def address(owner):
    return ("address", owner)


def read(place):
    return ("read", place)


def call(target, *args):
    return ("call", target, args)


def plus(left, right):
    return ("plus", left, right)


def expect(actual, expected):
    return ("assert", ("equal", actual, expected))


def closure(params, *body):
    return ("closure", params, body)


I32 = "i32"
CELL = "Cell<i32>"
REF = "&Cell<i32>"
BOOL = "bool"
VOID = "void"

WRITE = Function("write", (("target", REF), ("value", I32)), I32, (
    ("set", "target", name("value")),
    ("tail", read("target")),
))
READ = Function("get", (("target", REF),), I32, (("tail", read("target")),))
NOTIFY = Function("notify", (("cursor", REF), ("next", I32)), I32, (
    ("let", "status", cell(0)),
    ("let", "observer", closure((("value", I32),),
                               ("set", "status", name("value")),
                               ("tail", read("status")))),
    ("set", "cursor", name("next")),
    ("tail", call("observer", read("cursor"))),
))
SESSION = Function("session", (("initial", I32),), I32, (
    ("let", "owner", cell(name("initial"))),
    ("let", "advance", closure((("delta", I32),),
                              ("set", "owner", plus(read("owner"), name("delta"))),
                              ("tail", call("get", address("owner"))))),
    ("let", "first", call("advance", 2)),
    ("tail", plus(name("first"), call("advance", 3))),
))
NO_EFFECT = Function("no_effect", (), BOOL, (
    ("let", "seed", cell(1)),
    ("let", "deferred", closure((), ("tail", call("write", address("seed"), 9)))),
    ("tail", True),
))

CELL_CASES = {
    "cell-owner-move": CellProgram((), (
        ("let", "owner", cell(3)),
        ("set", "owner", 5),
        ("let", "moved", name("owner")),
        ("observe", read("moved")),
    )),
    "cell-shared-same-location": CellProgram((WRITE,), (
        ("let", "owner", cell(3)),
        ("block", (
            ("let", "shared", address("owner")),
            ("let", "alias", name("shared")),
            ("observe", call("write", name("alias"), 8)),
            ("observe", read("shared")),
            ("set", "alias", 12),
        )),
        ("let", "moved", name("owner")),
        ("observe", read("moved")),
    )),
    "cell-viewer-callback": CellProgram((NOTIFY,), (
        ("let", "cursor", cell(10)),
        ("let", "displayed", address("cursor")),
        ("let", "observed", call("notify", address("cursor"), 20)),
        expect(name("observed"), 20),
        expect(read("displayed"), 20),
        ("observe", name("observed")),
        ("observe", read("displayed")),
    )),
    "cell-closure-instances": CellProgram((READ, SESSION), (
        ("observe", call("session", 10)),
        ("observe", call("session", 40)),
    )),
    "cell-closure-snapshot": CellProgram((), (
        ("var", "seed", 2),
        ("let", "check", closure((), ("tail", name("seed")))),
        ("assign", "seed", 7),
        expect(call("check"), 2),
        ("observe", call("check")),
        ("observe", name("seed")),
    )),
    "cell-pure-guard": CellProgram((WRITE, READ, NO_EFFECT), (
        ("let", "owner", cell(5)),
        expect(call("get", address("owner")), 5),
        ("assert", call("no_effect")),
        ("observe", read("owner")),
    )),
    "cell-move-during-loan": CellProgram((), (
        ("let", "owner", cell(3)),
        ("let", "view", address("owner")),
        ("let", "moved", name("owner")),
    )),
    "cell-move-during-call": CellProgram((
        Function("consume", (("view", REF), ("owned", CELL)), VOID, ()),
    ), (
        ("let", "owner", cell(3)),
        ("discard", call("consume", address("owner"), name("owner"))),
    )),
    "cell-use-after-capture": CellProgram((), (
        ("let", "owner", cell(1)),
        ("let", "get", closure((), ("tail", read("owner")))),
        ("observe", read("owner")),
    )),
    "cell-capture-borrowed-alias": CellProgram((), (
        ("let", "owner", cell(1)),
        ("let", "view", address("owner")),
        ("let", "get", closure((), ("tail", read("view")))),
    )),
    "cell-move-out-of-capture": CellProgram((), (
        ("let", "owner", cell(1)),
        ("let", "get", closure((), ("let", "alias", name("owner")), ("tail", read("alias")))),
    )),
    "cell-capture-needs-explicit-borrow": CellProgram((READ,), (
        ("let", "owner", cell(1)),
        ("let", "read", closure((), ("tail", call("get", name("owner"))))),
    )),
    "cell-closure-argument-type": CellProgram((), (
        ("let", "same", closure((("value", I32),), ("tail", name("value")))),
        ("discard", call("same", True)),
    )),
    "cell-closure-value-escape": CellProgram((), (
        ("let", "read", closure((), ("tail", 1))),
        ("let", "escaped", name("read")),
    )),
    "cell-guard-panics": CellProgram((), (
        ("let", "owner", cell(4)),
        ("let", "view", address("owner")),
        ("observe", read("view")),
        expect(read("view"), 5),
        ("observe", 99),
    )),
    "cell-guard-write": CellProgram((), (
        ("let", "owner", cell(1)),
        ("let", "update", closure((), ("set", "owner", 7), ("tail", True))),
        ("assert", call("update")),
    )),
    "cell-guard-output": CellProgram((
        Function("publish", (), BOOL, (("observe", 21), ("tail", True))),
    ), (
        ("let", "report", closure((), ("tail", call("publish")))),
        ("assert", call("report")),
    )),
    "cell-guard-indirect-write": CellProgram((WRITE,), (
        ("let", "owner", cell(1)),
        ("let", "update", closure((), ("tail", call("write", address("owner"), 7)))),
        expect(call("update"), 7),
    )),
}


@dataclass(frozen=True)
class WaveCase:
    term: tuple
    phase: int = 1
    functions: tuple = ()
    check_precise: bool = False
    release: bool = False
    async_main: bool = False


WAVE_CASES = {
    "wave-scoped-timeout-borrow-cancel": WaveCase(
        term=(
            ("own", "ctx"),
            ("task", "local", (("shared", "ctx"),), (("own", "child"),), "timeout"),
            ("mutate", "ctx"),
        ),
        phase=2,
        release=True,
        async_main=True,
    ),
    "wave-parallel-borrow-rejected": WaveCase(
        term=(
            ("own", "ctx"),
            ("task", "parallel", (("shared", "ctx"),), (), "join"),
        ),
        phase=2,
        async_main=True,
    ),
    "wave-secret-move-and-drop": WaveCase(
        term=(
            ("own", "key", "secret"),
            ("move", "moved_key", "key"),
            ("use", "moved_key"),
        ),
        release=True,
    ),
    "wave-secret-use-after-move-rejected": WaveCase(
        term=(
            ("own", "key", "secret"),
            ("move", "moved_key", "key"),
            ("use", "key"),
        ),
    ),
    "wave-secret-print-rejected": WaveCase(
        term=(
            ("own", "key", "secret"),
            ("secret_sink", "key"),
        ),
    ),
    "wave-phi-map-impure-rejected": WaveCase(
        term=(("phi_map", (("call", "impure"),)),),
        functions=(("impure", (("sink",),)),),
    ),
    "wave-phi-precise-post-reveal-taint": WaveCase(
        term=(
            ("phi_reveal", "raw", "reveal.tag"),
            ("derive_str", "derived", "raw"),
            ("plaintext_sink", "derived"),
        ),
        check_precise=True,
    ),
    "wave-checked-div-vs-failstop": WaveCase(
        term=(
            ("own", "outer"),
            ("checked_div", (("c_num", 12), ("c_den", 0))),
            ("div", (("f_num", 12), ("f_den", 0))),
            ("use", "outer"),
        ),
        release=True,
    ),
}
