"""ISO EBNF 문법을 BNF로 바꾸고 Earley 방식으로 구문을 인식한다.

이 모듈은 특정 언어에 매이지 않은 일반 부품이다. 어휘 분석, 문맥 처리, 진단 문구는
호출하는 쪽이 맡는다. Python 3.9 표준 라이브러리만 쓰고, 입출력을 하지 않으며,
문법 안의 어떤 내용도 코드로 실행하지 않는다.

BNF 표현
    compile_ebnf()는 ``{비단말: [생성 규칙, ...]}`` 사전을 돌려준다. 생성 규칙은 기호
    문자열의 튜플이고 빈 튜플은 ε(빈 문자열)이다.

    - 따옴표로 감싼 단말에는 ``@``를 앞에 붙인다: ``"module"`` → ``'@module'``,
      ``"|"`` → ``'@|'``, ``'"'`` → ``'@"'``.
    - 소문자 이름과 생성된 보조 이름은 비단말이다. 보조 이름은 ``<규칙>#opt<n>``
      (``[ ]``), ``<규칙>#rep<n>`` (``{ }``), ``<규칙>#grp<n>`` (선택지가 둘 이상인
      ``( )``) 꼴이고, 규칙마다 앞에서부터(바깥 먼저) 번호를 매긴다. ``#``는 EBNF
      이름에 쓸 수 없으므로 문법의 이름과 겹치지 않는다.
    - 대문자 이름(IDENT, TOKEN 등)은 파서 밖의 어휘 단말이다. Recognizer는 사전의 키가
      아닌 기호를 모두 단말로 본다.

변환 규칙(언어를 그대로 보존한다)
    ``[ A | B ]``  →  N = ε | A | B
    ``{ A | B }``  →  N = ε | N A | N B        (왼쪽 재귀: Earley에서 선형 시간)
    ``( A | B )``  →  N = A | B               (선택지가 하나면 그 자리에 펼친다)
    ``n * X``      →  X를 n번 이어 붙인다
    같은 규칙 안의 중복 선택지와 ``N = N`` 꼴의 자기 단위 규칙은 언어를 바꾸지 않으므로
    지운다.

문법 표기
    ISO/IEC 14977의 기본 표기를 받는다. 이름 = 정의 ``;``, ``|`` 선택, 이어 쓰기(나란히
    쓰기 또는 ``,``), ``[ ]``, ``{ }``, ``( )``, ``n * x``, 예외 ``a - b``, 특수 시퀀스
    ``? ... ?``, 중첩 가능한 주석 ``(* ... *)``. 따옴표 단말 안의 역슬래시는 보통
    문자이고(``"\\"``는 역슬래시 하나), 단말은 같은 줄에서 닫혀야 한다. 주석 안의 글은
    ``(*``와 ``*)``의 중첩만 추적한다. 대체 표기(``/``, ``!``, ``(/ /)``, ``(: :)``, 종결자
    ``.``)는 받지 않는다.

    모든 규칙을 구문 검사하지만, BNF로 바꾸는 것은 소문자 규칙과 ``include``로 지정한
    규칙(기본은 정의되어 있으면 ``KEYWORDS``)뿐이다. 나머지 대문자 규칙의 오른쪽은
    어휘 분석기가 맡는 설명으로 보고 참조나 의미를 검사하지 않는다. 바꾸는 규칙
    안에서는 예외와 특수 시퀀스를 쓸 수 없고, 소문자 참조는 정의된 규칙이어야 한다.
"""

import bisect
import difflib
import heapq
import string
from types import MappingProxyType
from typing import (Callable, Dict, FrozenSet, Iterable, List, Mapping, NoReturn, Optional,
                    Tuple)

__all__ = ["END", "GrammarError", "ParseError", "Recognizer", "compile_ebnf"]

#: ParseError.expected에서 "입력 끝"을 뜻하는 표지.
END = "$end"

Rules = Dict[str, List[Tuple[str, ...]]]

_MAX_REPEAT = 1000
_LETTERS = frozenset(string.ascii_letters)
_NAME_CHARS = frozenset(string.ascii_letters + string.digits + "_")
_DIGITS = frozenset(string.digits)
_PUNCT = frozenset("=|,;()[]{}-*")
_OPEN = {"(": ")", "[": "]", "{": "}"}
_KIND_OF_OPEN = {"(": "grp", "[": "opt", "{": "rep"}
# 항(term)을 시작할 수 있는 토큰 종류.
_TERM_START = frozenset(("name", "int", "str", "special", "(", "[", "{"))
_PRIMARY_START = _TERM_START - {"int"}


class GrammarError(ValueError):
    """잘못된 EBNF 문법. ``line``과 ``column``은 1부터 센다(열은 문자 단위)."""

    def __init__(self, message: str, line: int, column: int) -> None:
        self.message = message
        self.line = line
        self.column = column
        super().__init__("line %d, column %d: %s" % (line, column, message))

    def __reduce__(self):
        return (type(self), (self.message, self.line, self.column))


class ParseError(Exception):
    """인식 실패.

    ``position``은 도달할 수 있었던 가장 먼 입력 위치이고, ``expected``는 그 위치에서
    받을 수 있었던 단말(``'@...'`` 또는 대문자 이름)의 frozenset이다. 그 위치까지가 이미
    완전한 문장이었다면 ``END``(``'$end'``)도 들어 있다.
    """

    def __init__(self, position: int, expected: FrozenSet[str]) -> None:
        self.position = position
        self.expected = frozenset(expected)
        super().__init__("syntax error at position %d: %s"
                         % (position, _describe_expected(self.expected)))

    def __reduce__(self):
        return (type(self), (self.position, self.expected))


def _show_symbol(sym: str) -> str:
    if sym == END:
        return "end of input"
    if sym.startswith("@"):
        return repr(sym[1:])
    return sym


def _describe_expected(expected: FrozenSet[str], limit: int = 20) -> str:
    # 해시 무작위화와 상관없이 같은 문구가 나오도록 정렬한다. '$end'는 맨 뒤에 둔다.
    names = sorted(s for s in expected if s != END)
    if END in expected:
        names.append(END)
    if not names:
        return "no valid continuation"
    shown = [_show_symbol(s) for s in names[:limit]]
    if len(names) > limit:
        shown.append("... (%d more)" % (len(names) - limit))
    if len(shown) == 1:
        return "expected " + shown[0]
    return "expected one of " + ", ".join(shown)


# ───────────────────────────── EBNF 토큰화 ─────────────────────────────

class _Tok:
    __slots__ = ("kind", "value", "pos")

    def __init__(self, kind: str, value: str, pos: int) -> None:
        self.kind = kind    # 'name' 'int' 'str' 'special' 'eof' 또는 구두점 문자 자체
        self.value = value
        self.pos = pos      # 문법 텍스트 안의 문자 오프셋


class _Source:
    """오프셋을 행·열로 바꾸고 GrammarError를 만든다."""

    def __init__(self, text: str) -> None:
        self.text = text
        self.starts = [0]
        for k, ch in enumerate(text):
            if ch == "\n":
                self.starts.append(k + 1)

    def where(self, pos: int) -> Tuple[int, int]:
        ln = bisect.bisect_right(self.starts, pos) - 1
        return ln + 1, pos - self.starts[ln] + 1

    def at(self, pos: int) -> str:
        return "line %d, column %d" % self.where(pos)

    def fail(self, pos: int, message: str) -> NoReturn:
        line, column = self.where(pos)
        raise GrammarError(message, line, column)


def _skip_comment(text: str, start: int, src: _Source) -> int:
    """``(*``에서 시작하는 (중첩 가능한) 주석 뒤의 오프셋을 돌려준다."""
    depth = 0
    j, n = start, len(text)
    while j < n:
        if text.startswith("(*", j):
            depth += 1
            j += 2
        elif text.startswith("*)", j):
            depth -= 1
            j += 2
            if depth == 0:
                return j
        else:
            j += 1
    src.fail(start, "unterminated comment (comments nest: every '(*' needs its own '*)')")


def _tokenize(src: _Source) -> List[_Tok]:
    text = src.text
    toks: List[_Tok] = []
    i, n = 0, len(text)
    if text.startswith("﻿"):
        i = 1
    while i < n:
        c = text[i]
        if c.isspace():
            i += 1
        elif c == "(" and text.startswith("(*", i):
            i = _skip_comment(text, i, src)
        elif c == '"' or c == "'":
            # ISO 단말: 역슬래시 같은 이스케이프는 없고, 같은 따옴표가 나오면 끝난다.
            j = i + 1
            while j < n and text[j] != c and text[j] not in "\r\n":
                j += 1
            if j >= n or text[j] != c:
                src.fail(i, "unterminated terminal string (close the %s on the same line)" % c)
            if j == i + 1:
                src.fail(i, "empty terminal string %s%s is not allowed; use an optional "
                            "or an empty alternative instead" % (c, c))
            toks.append(_Tok("str", text[i + 1:j], i))
            i = j + 1
        elif c == "?":
            j = text.find("?", i + 1)
            if j < 0:
                src.fail(i, "unterminated special sequence '?'")
            toks.append(_Tok("special", text[i + 1:j], i))
            i = j + 1
        elif c in _LETTERS:
            j = i + 1
            while j < n and text[j] in _NAME_CHARS:
                j += 1
            toks.append(_Tok("name", text[i:j], i))
            i = j
        elif c in _DIGITS:
            j = i + 1
            while j < n and text[j] in _DIGITS:
                j += 1
            toks.append(_Tok("int", text[i:j], i))
            i = j
        elif c == "*" and text.startswith("*)", i):
            src.fail(i, "'*)' outside a comment (unbalanced comment delimiters?)")
        elif c in _PUNCT:
            toks.append(_Tok(c, c, i))
            i += 1
        else:
            hint = ""
            if c in "/!.":
                hint = " (ISO alternative representations are not supported; use '|' and ';')"
            src.fail(i, "unexpected character %r%s" % (c, hint))
    toks.append(_Tok("eof", "", n))
    return toks


def _describe(tok: _Tok) -> str:
    if tok.kind == "name":
        return "name '%s'" % tok.value
    if tok.kind == "int":
        return "integer %s" % tok.value
    if tok.kind == "str":
        return "terminal %r" % tok.value
    if tok.kind == "special":
        return "special sequence"
    if tok.kind == "eof":
        return "end of grammar"
    return "'%s'" % tok.kind


# ───────────────────────────── EBNF 구문 분석 ─────────────────────────────
# 노드는 튜플이다(두 번째 원소는 오프셋):
#   ("alt", pos, [seq, ...])        ("seq", pos, [term, ...])
#   ("lit", pos, text)  ("ref", pos, name)  ("special", pos, text)
#   ("opt" | "rep" | "grp", pos, alt)
#   ("times", pos, n, primary)      ("except", pos, base, exception)

class _Parser:
    def __init__(self, toks: List[_Tok], src: _Source) -> None:
        self.toks = toks
        self.k = 0
        self.src = src
        self.rule_tok: Optional[_Tok] = None

    def peek(self, ahead: int = 0) -> _Tok:
        return self.toks[min(self.k + ahead, len(self.toks) - 1)]

    def take(self) -> _Tok:
        tok = self.toks[self.k]
        if tok.kind != "eof":
            self.k += 1
        return tok

    def syntax(self) -> List[Tuple[str, int, tuple]]:
        rules = []
        while self.peek().kind != "eof":
            rules.append(self.rule())
        return rules

    def rule(self) -> Tuple[str, int, tuple]:
        name = self.take()
        if name.kind != "name":
            self.src.fail(name.pos, "expected a rule name, found %s" % _describe(name))
        eq = self.take()
        if eq.kind != "=":
            self.src.fail(eq.pos, "expected '=' after rule name '%s', found %s"
                          % (name.value, _describe(eq)))
        self.rule_tok = name
        body = self.alts()
        end = self.take()
        if end.kind != ";":
            self.bad_end(end)
        return name.value, name.pos, body

    def bad_end(self, tok: _Tok) -> None:
        rule = self.rule_tok
        assert rule is not None
        if tok.kind == "eof":
            self.src.fail(tok.pos, "unexpected end of grammar: rule '%s' (%s) is missing ';'"
                          % (rule.value, self.src.at(rule.pos)))
        if tok.kind in (")", "]", "}"):
            self.src.fail(tok.pos, "unmatched '%s' in rule '%s'" % (tok.kind, rule.value))
        if tok.kind == "*":
            self.src.fail(tok.pos, "'*' must follow an integer repetition count ('3 * x')")
        self.src.fail(tok.pos, "expected ';' to end rule '%s', found %s"
                      % (rule.value, _describe(tok)))

    def alts(self) -> tuple:
        pos = self.peek().pos
        seqs = [self.seq()]
        while self.peek().kind == "|":
            self.take()
            seqs.append(self.seq())
        return ("alt", pos, seqs)

    def seq(self) -> tuple:
        pos = self.peek().pos
        terms = []
        while True:
            tok = self.peek()
            if tok.kind not in _TERM_START:
                break
            if tok.kind == "name" and self.peek(1).kind == "=":
                rule = self.rule_tok
                assert rule is not None
                self.src.fail(tok.pos, "missing ';' before rule '%s' (rule '%s' at %s is not "
                              "terminated)" % (tok.value, rule.value, self.src.at(rule.pos)))
            terms.append(self.term())
            if self.peek().kind == ",":
                self.take()
                if self.peek().kind not in _TERM_START:
                    self.src.fail(self.peek().pos, "expected a term after ',', found %s"
                                  % _describe(self.peek()))
        return ("seq", pos, terms)

    def term(self) -> tuple:
        base = self.factor()
        if self.peek().kind == "-":
            minus = self.take()
            if self.peek().kind not in _TERM_START:
                self.src.fail(self.peek().pos, "expected an exception after '-', found %s"
                              % _describe(self.peek()))
            return ("except", minus.pos, base, self.factor())
        return base

    def factor(self) -> tuple:
        tok = self.peek()
        if tok.kind != "int":
            return self.primary()
        self.take()
        star = self.take()
        if star.kind != "*":
            self.src.fail(star.pos, "expected '*' after repetition count %s, found %s"
                          % (tok.value, _describe(star)))
        if self.peek().kind not in _PRIMARY_START:
            self.src.fail(self.peek().pos, "expected a primary after '%s *', found %s"
                          % (tok.value, _describe(self.peek())))
        return ("times", tok.pos, int(tok.value), self.primary())

    def primary(self) -> tuple:
        tok = self.take()
        kind = tok.kind
        if kind == "name":
            return ("ref", tok.pos, tok.value)
        if kind == "str":
            return ("lit", tok.pos, tok.value)
        if kind == "special":
            return ("special", tok.pos, tok.value)
        if kind in _OPEN:
            body = self.alts()
            close = self.take()
            if close.kind != _OPEN[kind]:
                self.src.fail(close.pos, "expected '%s' to close '%s' at %s, found %s"
                              % (_OPEN[kind], kind, self.src.at(tok.pos), _describe(close)))
            return (_KIND_OF_OPEN[kind], tok.pos, body)
        self.src.fail(tok.pos, "expected a term, found %s" % _describe(tok))


# ───────────────────────────── BNF 변환 ─────────────────────────────

def _case(name: str) -> Optional[str]:
    """'lower', 'upper', 또는 대소문자가 섞였으면 None. 이름은 ASCII 글자로 시작한다."""
    if name.islower():
        return "lower"
    if name.isupper():
        return "upper"
    return None


_MIXED = ("name '%s' mixes upper- and lowercase letters; use lowercase for syntax rules "
          "and UPPERCASE for lexical rules")


# EBNF의 선택·반복·선택적 그룹을 보조 규칙으로 바꾼다. 인식기는 변환된 하나의 BNF 표현만 처리하면 된다.
class _Compiler:
    def __init__(self, src: _Source, lower: List[str]) -> None:
        self.src = src
        self.lower = lower            # 정의 순서대로 놓인 소문자 규칙 이름
        self.lower_set = frozenset(lower)
        self.out: Rules = {}
        self.owner = ""
        self.count = 0

    def rule(self, name: str, body: tuple) -> None:
        self.owner, self.count = name, 0
        self.out[name] = []           # 보조 규칙보다 앞에 오도록 자리를 먼저 잡는다
        self.out[name] = self.finish(name, self.alts(body))

    @staticmethod
    def finish(name: str, alts: List[Tuple[str, ...]]) -> List[Tuple[str, ...]]:
        seen = set()
        result = []
        for alt in alts:
            if alt == (name,) or alt in seen:
                continue
            seen.add(alt)
            result.append(alt)
        return result

    def helper(self, kind: str) -> str:
        self.count += 1
        name = "%s#%s%d" % (self.owner, kind, self.count)
        self.out[name] = []           # 앞선 순서(바깥 먼저)로 사전에 넣는다
        return name

    def alts(self, node: tuple) -> List[Tuple[str, ...]]:
        return [tuple(self.seq(s)) for s in node[2]]

    def seq(self, node: tuple) -> List[str]:
        syms: List[str] = []
        for term in node[2]:
            syms.extend(self.term(term))
        return syms

    def term(self, node: tuple) -> List[str]:
        kind, pos = node[0], node[1]
        if kind == "lit":
            return ["@" + node[2]]
        if kind == "ref":
            return [self.ref(pos, node[2])]
        if kind == "grp":
            seqs = node[2][2]
            if len(seqs) == 1:
                return self.seq(seqs[0])
            name = self.helper("grp")
            self.out[name] = self.finish(name, self.alts(node[2]))
            return [name]
        if kind == "opt":
            name = self.helper("opt")
            self.out[name] = self.finish(name, [()] + self.alts(node[2]))
            return [name]
        if kind == "rep":
            name = self.helper("rep")
            body = [(name,) + alt for alt in self.alts(node[2])]
            self.out[name] = self.finish(name, [()] + body)
            return [name]
        if kind == "times":
            if node[2] > _MAX_REPEAT:
                self.src.fail(pos, "repetition count %d exceeds the limit of %d"
                              % (node[2], _MAX_REPEAT))
            return self.term(node[3]) * node[2]
        if kind == "except":
            self.src.fail(pos, "exception '-' is not supported in syntax rules (it has no "
                               "general BNF equivalent); move it into an UPPERCASE lexical rule")
        if kind == "special":
            self.src.fail(pos, "special sequence '? ... ?' cannot appear in a syntax rule; "
                               "move it into an UPPERCASE lexical rule")
        raise AssertionError("unknown node %r" % (kind,))

    def ref(self, pos: int, name: str) -> str:
        case = _case(name)
        if case == "upper":
            return name
        if case is None:
            self.src.fail(pos, _MIXED % name)
        if name not in self.lower_set:
            hint = difflib.get_close_matches(name, self.lower, n=1)
            more = " (did you mean '%s'?)" % hint[0] if hint else ""
            self.src.fail(pos, "undefined syntax rule '%s'%s" % (name, more))
        return name


def compile_ebnf(text: str, *, include: Optional[Iterable[str]] = None) -> Rules:
    """ISO EBNF 텍스트를 BNF 사전으로 바꾼다.

    소문자 규칙 전부와 ``include``의 규칙을 정의 순서대로 담고, 각 규칙 바로 뒤에 그
    규칙에서 생긴 보조 규칙을 둔다. ``include``를 주지 않으면 ``KEYWORDS``가 정의되어
    있을 때 그것을 넣는다. ``include``에 준 이름은 정의되어 있어야 한다. 잘못된 문법은
    행·열이 붙은 GrammarError로 거부한다. 돌려준 사전은 새 객체이므로 Recognizer에
    넘기기 전에 고쳐도 된다.
    """
    if not isinstance(text, str):
        raise TypeError("grammar text must be str, not %s" % type(text).__name__)
    src = _Source(text)
    parsed = _Parser(_tokenize(src), src).syntax()
    if not parsed:
        src.fail(0, "grammar defines no rules")

    defined: Dict[str, int] = {}
    for name, pos, _ in parsed:
        if name in defined:
            src.fail(pos, "duplicate definition of rule '%s' (first defined at %s)"
                     % (name, src.at(defined[name])))
        if _case(name) is None:
            src.fail(pos, _MIXED % name)
        defined[name] = pos

    if include is None:
        wanted = [n for n in ("KEYWORDS",) if n in defined]
    else:
        if isinstance(include, str):
            raise TypeError("include must be an iterable of rule names, not a str")
        wanted = list(include)
        for name in wanted:
            if name not in defined:
                raise ValueError("include: rule %r is not defined in the grammar" % (name,))

    lower = [n for n, _, _ in parsed if _case(n) == "lower"]
    selected = set(lower)
    selected.update(wanted)
    compiler = _Compiler(src, lower)
    for name, _, body in parsed:
        if name in selected:
            compiler.rule(name, body)
    return compiler.out


# ───────────────────────────── Earley 인식기 ─────────────────────────────

Match = Callable[[str, int], Optional[int]]


# 위치마다 가능한 파서 상태를 모아 진행한다. 같은 상태를 여러 번 확장하지 않아 빈 규칙이나 왼쪽 재귀가 있어도 종료한다.
class Recognizer:
    """BNF 사전에 대한 Earley 인식기. 파스 트리나 의미 동작은 만들지 않는다.

    ``rules``의 키가 비단말이고, 생성 규칙에 나오지만 키가 아닌 기호는 단말이다.
    생성할 때 규칙을 복사해 표를 만들므로, 이후에 원래 사전을 고쳐도 영향이 없다.
    정규화한 규칙은 읽기 전용 ``rules``로, 단말은 처음 나온 순서대로 ``terminals``로,
    ε을 유도하는 비단말은 ``nullable``로 볼 수 있다.

    구현: 생성 규칙을 정수 LR(0) 항목 표로 펼치고, 널 가능성과 FIRST 집합(비트마스크)을
    미리 계산한다. 예측은 Aycock-Horspool 방식으로 널 가능 비단말을 즉시 건너뛰므로
    이미 끝난 빈 완성도 놓치지 않는다. 예측할 생성 규칙은 FIRST에 든 단말이 현재 위치에서
    맞는 것(또는 널 가능한 것)만 넣는다. 맞지 않는 규칙은 어차피 진행할 수 없으므로 인식
    결과는 바뀌지 않고, 실패 시 기대 단말은 남은 항목의 FIRST로 되살린다. 위치마다 같은
    단말은 한 번만 match한다. 왼쪽 재귀(반복 변환 포함)는 선형이고, ``a ?? a ?? ...``처럼
    접두부마다 완성되는 오른쪽 재귀 연쇄는 Leo 최적화로 이차 시간을 피한다.
    """

    def __init__(self, rules: Mapping[str, Iterable[Iterable[str]]]) -> None:
        if not isinstance(rules, Mapping):
            raise TypeError("rules must be a mapping of nonterminal -> productions")
        norm: Dict[str, Tuple[Tuple[str, ...], ...]] = {}
        for name, alts in rules.items():
            if not isinstance(name, str) or not name:
                raise TypeError("nonterminal names must be non-empty str, got %r" % (name,))
            if name == END:
                raise ValueError("%r is reserved for end of input" % END)
            if isinstance(alts, str):
                raise TypeError("productions of %r must be a list of sequences, not a str" % name)
            prods = []
            for alt in alts:
                if isinstance(alt, str):
                    raise TypeError("production of %r must be a sequence of symbols, not the "
                                    "str %r" % (name, alt))
                seq = tuple(alt)
                for sym in seq:
                    if not isinstance(sym, str) or not sym:
                        raise TypeError("symbols must be non-empty str; %r has %r" % (name, sym))
                    if sym == END:
                        raise ValueError("%r is reserved for end of input (rule %r)" % (END, name))
                prods.append(seq)
            norm[name] = tuple(prods)
        self.rules: Mapping[str, Tuple[Tuple[str, ...], ...]] = MappingProxyType(norm)

        nts = list(norm)
        nt_id = {n: k for k, n in enumerate(nts)}
        terms: List[str] = []
        t_id: Dict[str, int] = {}
        for n in nts:
            for seq in norm[n]:
                for sym in seq:
                    if sym not in nt_id and sym not in t_id:
                        t_id[sym] = len(terms)
                        terms.append(sym)
        self.terminals: Tuple[str, ...] = tuple(terms)
        self._nt_id = nt_id

        # LR(0) 항목 표. 기호 부호: 비단말 >= 0, 단말 t는 ~t(< 0), 점이 끝이면 None.
        lr_next: List[Optional[int]] = []
        lr_lhs: List[int] = []
        prods_of: List[List[int]] = [[] for _ in nts]
        for n in nts:
            a = nt_id[n]
            for seq in norm[n]:
                prods_of[a].append(len(lr_next))
                for sym in seq:
                    lr_next.append(nt_id[sym] if sym in nt_id else ~t_id[sym])
                    lr_lhs.append(a)
                lr_next.append(None)
                lr_lhs.append(a)
        # 시작 기호마다 보강 규칙 '^a -> a'를 둔다. 좌변 -1은 어디에도 완성되지 않는다.
        aug = []
        for a in range(len(nts)):
            aug.append(len(lr_next))
            lr_next.extend((a, None))
            lr_lhs.extend((-1, -1))

        nullable = [False] * len(nts)
        changed = True
        while changed:
            changed = False
            for a, bases in enumerate(prods_of):
                if nullable[a]:
                    continue
                for k in bases:
                    while True:
                        sym = lr_next[k]
                        if sym is None or sym < 0 or not nullable[sym]:
                            break
                        k += 1
                    if sym is None:
                        nullable[a] = changed = True
                        break

        first = [0] * len(nts)
        changed = True
        while changed:
            changed = False
            for a, bases in enumerate(prods_of):
                mask = first[a]
                for k in bases:
                    while True:
                        sym = lr_next[k]
                        if sym is None:
                            break
                        if sym < 0:
                            mask |= 1 << ~sym
                            break
                        mask |= first[sym]
                        if not nullable[sym]:
                            break
                        k += 1
                if mask != first[a]:
                    first[a] = mask
                    changed = True

        # 점 뒤에 남은 접미부의 FIRST와 널 가능성.
        size = len(lr_next)
        first_lr = [0] * size
        null_lr = [True] * size
        k = size - 1
        while k >= 0:
            sym = lr_next[k]
            if sym is not None:
                if sym < 0:
                    first_lr[k] = 1 << ~sym
                    null_lr[k] = False
                else:
                    rest = first_lr[k + 1] if nullable[sym] else 0
                    first_lr[k] = first[sym] | rest
                    null_lr[k] = nullable[sym] and null_lr[k + 1]
            k -= 1

        self.nullable: FrozenSet[str] = frozenset(n for n in nts if nullable[nt_id[n]])
        self._lr_next = lr_next
        self._lr_lhs = lr_lhs
        self._aug = aug
        self._nullable = nullable
        self._first_lr = first_lr
        self._predict = [tuple((b, first_lr[b], null_lr[b]) for b in bases) for bases in prods_of]
        self._all_terms = (1 << len(terms)) - 1

    def parse(self, start: str, length: int, match: Match, *,
              on_prefix: Optional[Callable[[int], None]] = None) -> None:
        """위치 0에서 ``length``까지 전부가 ``start``에서 유도되면 None을 돌려준다.

        ``match(terminal, pos)``는 ``pos``에서 그 단말이 맞으면 ``pos < next <= length``인
        다음 위치를, 아니면 None을 돌려준다. 단말 하나가 위치 여러 개를 건너뛰어도 된다.
        같은 (단말, 위치)로는 한 번만 부르고, ``pos == length``에서는 부르지 않는다.
        인식에 실패하면 ParseError를 던진다.
        on_prefix가 있으면 시작 규칙이 완성된 각 입력 위치를 오름차순으로 전달한다.
        """
        a0 = self._nt_id.get(start) if isinstance(start, str) else None
        if a0 is None:
            raise ValueError("unknown start symbol %r" % (start,))
        if isinstance(length, bool) or not isinstance(length, int) or length < 0:
            raise ValueError("length must be a non-negative int, got %r" % (length,))

        lr_next = self._lr_next
        lr_lhs = self._lr_lhs
        nullable = self._nullable
        predict = self._predict
        terms = self.terminals
        stride = length + 1           # 항목 키 = lr * stride + origin
        push = heapq.heappush
        pop = heapq.heappop

        start_key = self._aug[a0] * stride
        accept_key = start_key + stride
        pending = {0: ([start_key], {start_key})}
        heap = [0]
        waits: Dict[int, Dict[int, List[int]]] = {}
        leos: Dict[int, Dict[int, Optional[int]]] = {}
        last_pos = 0
        last_items: List[int] = []
        last_keys = set()

        def scan(t: int, i: int) -> Optional[int]:
            j = match(terms[t], i)
            if j is None:
                return None
            if type(j) is not int:
                if isinstance(j, bool) or not isinstance(j, int):
                    raise TypeError("match(%r, %d) returned %r; expected None or int"
                                    % (terms[t], i, j))
                j = int(j)
            if not i < j <= length:
                raise ValueError("match(%r, %d) returned %d; expected None or a position in "
                                 "(%d, %d]" % (terms[t], i, j, i, length))
            return j

        def leo_top(org: int, a: int) -> Optional[int]:
            # Leo 최적화. 집합 org에서 a를 기다리는 항목이 하나뿐이고 a를 넘으면 바로
            # 완성된다면, a의 완성은 그 항목의 완성으로 결정적으로 이어진다. 이 연쇄의 맨 위
            # 완성 항목 키를 (org, a)마다 메모한다. 키는 현재 위치와 무관하므로 이후의 모든
            # 위치에서 다시 쓸 수 있다. 조건이 맞지 않으면 None(보통 완성).
            chain = []
            seen = set()
            o, s = org, a
            top: Optional[int] = None
            while True:
                memo = leos[o]
                if s in memo:
                    top = memo[s]
                    break
                w = waits[o].get(s)
                if w is None or len(w) != 1 or lr_next[w[0] // stride] is not None:
                    memo[s] = None
                    break
                if (o, s) in seen:       # 순환 방어: 연쇄 전체를 보통 완성으로 돌린다
                    for m, s2, _ in chain:
                        m[s2] = None
                    return None
                seen.add((o, s))
                nk = w[0]
                chain.append((memo, s, nk))
                lr2, o = divmod(nk, stride)
                s = lr_lhs[lr2]
            for m, s2, nk in reversed(chain):
                if top is None:
                    top = nk
                m[s2] = top
            return leos[org][a]

        while heap:
            i = pop(heap)
            items, keys = pending.pop(i)
            wait: Dict[int, List[int]] = {}
            waits[i] = wait
            leos[i] = {}
            found: Dict[int, int] = {}
            matched = 0
            # 입력 끝에서는 모든 단말을 "시도했고 맞지 않음"으로 둔다.
            tested = self._all_terms if i == length else 0
            idx = 0
            while idx < len(items):
                key = items[idx]
                idx += 1
                lr, org = divmod(key, stride)
                sym = lr_next[lr]
                if sym is None:
                    # 완성. 빈 완성(org == i)은 예측 때 널 가능 건너뛰기로 이미 처리했다.
                    if org != i:
                        a = lr_lhs[lr]
                        memo = leos[org]
                        top = memo[a] if a in memo else leo_top(org, a)
                        if top is not None:
                            if top not in keys:
                                keys.add(top)
                                items.append(top)
                        else:
                            w = waits[org].get(a)
                            if w:
                                for nk in w:
                                    if nk not in keys:
                                        keys.add(nk)
                                        items.append(nk)
                elif sym >= 0:
                    nk = key + stride
                    w = wait.get(sym)
                    if w is None:
                        wait[sym] = [nk]
                        for base, fmask, nul in predict[sym]:
                            if not nul and not fmask & matched:
                                need = fmask & ~tested
                                ok = False
                                while need:
                                    low = need & -need
                                    need ^= low
                                    tested |= low
                                    t = low.bit_length() - 1
                                    j = scan(t, i)
                                    if j is not None:
                                        matched |= low
                                        found[t] = j
                                        ok = True
                                        break
                                if not ok:
                                    continue
                            pk = base * stride + i
                            if pk not in keys:
                                keys.add(pk)
                                items.append(pk)
                    else:
                        w.append(nk)
                    if nullable[sym] and nk not in keys:
                        keys.add(nk)
                        items.append(nk)
                else:
                    t = ~sym
                    low = 1 << t
                    if tested & low:
                        j = found.get(t)
                    else:
                        tested |= low
                        j = scan(t, i)
                        if j is not None:
                            matched |= low
                            found[t] = j
                    if j is not None:
                        nk = key + stride
                        nxt = pending.get(j)
                        if nxt is None:
                            pending[j] = ([nk], {nk})
                            push(heap, j)
                        elif nk not in nxt[1]:
                            nxt[1].add(nk)
                            nxt[0].append(nk)
            if on_prefix is not None and accept_key in keys:
                on_prefix(i)
            last_pos, last_items, last_keys = i, items, keys

        if last_pos == length and accept_key in last_keys:
            return None
        first_lr = self._first_lr
        mask = 0
        for key in last_items:
            mask |= first_lr[key // stride]
        expected = set()
        while mask:
            low = mask & -mask
            mask ^= low
            expected.add(terms[low.bit_length() - 1])
        if last_pos < length and accept_key in last_keys:
            expected.add(END)
        raise ParseError(last_pos, frozenset(expected))
