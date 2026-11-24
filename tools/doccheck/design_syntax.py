"""Salus 코드를 실행하지 않고 체크인된 EBNF에 맞춰 설계 예제를 파싱한다."""

import re

from design_lexer import Lexer, Problem, DIGITS
from ebnf import compile_ebnf, GrammarError, ParseError, Recognizer


def _spellings(rules, name):
    result, seen, remaining = set(), set(), [name]
    while remaining:
        rule = remaining.pop()
        if rule in seen:
            continue
        seen.add(rule)
        for production in rules[rule]:
            for symbol in production:
                if symbol.startswith("@"):
                    result.add(symbol[1:])
                elif symbol in rules:
                    remaining.append(symbol)
    return result


def _condition(rules):
    # 구조체 리터럴 금지 문맥을 구분자 없는 피연산자로 전파한다. 호출,
    # 인덱스, 괄호, 타입 인수와 중첩 블록은 각자의 문맥을 연다.
    boundaries = {"literal", "path_expr", "macro_call", "enclosed_expr", "postfix_op",
                  "question_suffix", "call_args", "cast_type", "type", "block_like_expr",
                  "block", "closure_param", "borrow_amp"}

    def clone(name):
        if name not in rules or name in boundaries:
            return name
        target = "#condition:" + name
        if target not in rules:
            rules[target] = []
            rules[target] = [tuple(clone(symbol) for symbol in production)
                             for production in rules[name] if "struct_lit" not in production]
        return target

    rules["cond_expr"] = rules[clone("cond_expr")]


# EBNF에서 얻은 문법과 Salus 렉서의 전용 터미널을 연결한다. 문서 예시와 독립 파일이 같은 선언 문법을 사용한다.
class DesignGrammar:
    def __init__(self, grammar_text):
        rules = compile_ebnf(grammar_text)
        required = {"file", "expr", "stmt", "import_decl", "inner_attr", "outer_attr", "KEYWORDS",
                    "cond_expr", "unit_annot", "numeric_literal",
                    "type_close", "borrow_amp", "tuple_index", "let_failure", "block", "struct_body"}
        missing = sorted(required.difference(rules))
        if missing:
            raise GrammarError("missing Salus production: " + ", ".join(missing), 1, 1)
        self.keywords = _spellings(rules, "KEYWORDS")
        self.units = Recognizer(rules)
        supported = {"IDENT", "LIFETIME", "INT", "FLOAT", "STRING", "FSTRING", "CHAR", "TOKEN",
                     "UNIT_SYM", "UNIT_ANNOT", "UNIT_EXP", "UNIT_FACTOR"}
        unknown = sorted(t for t in self.units.terminals if not t.startswith("@") and t not in supported)
        if unknown:
            raise GrammarError("no Salus lexer for terminal: " + ", ".join(unknown), 1, 1)
        _condition(rules)
        for name, plain, contextual in (("type_close", "@>", "TYPE_CLOSE"),
                                        ("borrow_amp", "@&", "BORROW_AMP"),
                                        ("tuple_index", "INT", "TUPLE_INDEX"),
                                        ("let_failure", "@else", "LET_ELSE")):
            rules[name] = [tuple(contextual if sym == plain else sym for sym in production)
                           for production in rules[name]]
        # 숫자 뒤에 '['가 오면 단위 렉서만 이를 소비할 수 있다.
        # 두 하위 파서 모두 여전히 입력 EBNF에서 생성된 생성 규칙을 사용한다.
        rules["unit_annot"] = [("UCUM",)]
        self.numbers = Recognizer(rules)
        rules["numeric_literal"] = [("NUMBER_LITERAL",)]
        self.files = Recognizer(rules)
        # Markdown 예시의 완전한 본문만 생략을 허용한다.
        for name in ("block", "struct_body"):
            rules[name] = rules[name] + [("@{", "@...", "@}")]
        rules["doc#statements"] = [(), ("doc#statements", "stmt")]
        self.docs = Recognizer(rules)


# 숫자, 공백, EBNF 단위 구분자를 제외한 출력 가능한 ASCII 문자다. 부호
# 바로 뒤에 숫자가 오면 m-2처럼 거듭제곱이 시작된다.
UNIT_WORD = re.compile(r"(?:(?![\[\]{}()./0-9]|[+-][0-9])[!-~])+")
UNIT_POWER = re.compile(r"[+-]?[0-9]+")
UNIT_FACTOR = re.compile(r"[0-9]+")


class Source:
    def __init__(self, grammar, text, doc=False):
        self.grammar = grammar
        self.parser = grammar.docs if doc else grammar.files
        self.text = text
        self.lexer = Lexer(text, lambda begin: self.prefix_ends("expr", begin), grammar.keywords)
        self.units = {}
        self.previous = {}  # 중간의 공백/주석 앞에서 실제 토큰이 끝나는 위치다.

    def parse(self, start, begin=0, end=None, parser=None, *, on_prefix=None):
        end = len(self.text) if end is None else end
        begin = min(self.lexer.skip(begin), end)
        failure = None

        def match(terminal, pos):
            nonlocal failure
            if begin + pos >= end:
                return None
            try:
                stop = self._match(terminal, begin + pos)
                if stop is not None and stop <= end:
                    following = min(self.lexer.skip(stop), end)
                    self.previous[following] = stop
                    return following - begin
            except Problem as problem:
                if failure is None or problem.offset > failure.offset:
                    failure = problem
            return None

        try:
            callback = (lambda p: on_prefix(begin + p)) if on_prefix is not None else None
            (parser or self.parser).parse(start, end - begin, match, on_prefix=callback)
        except ParseError as problem:
            at = begin + problem.position
            if failure is not None and failure.offset >= at:
                raise failure
            labels = {"IDENT": "identifier", "NUMBER_LITERAL": "number", "$end": "end of input",
                      "TYPE_CLOSE": ">", "BORROW_AMP": "&", "UCUM": "unit", "LET_ELSE": "else"}
            expected = sorted({t[1:] if t.startswith("@") else labels.get(t, t)
                               for t in problem.expected})
            token = self.lexer.tokens.get(at)
            encountered = repr(token.text) if token else repr(self.text[at:at + 1])
            message = "unexpected " + (encountered if at < end else "end of input")
            message += ", expected " + ", ".join(repr(x) for x in expected[:8])
            if len(expected) > 8:
                message += ", …"
            raise Problem(at, message) from None

    def prefix_ends(self, start, begin):
        """다른 소스가 뒤따르는 것을 포함한 모든 완전한 문법 접두부다."""
        ends = []
        try:
            self.parse(start, begin, on_prefix=ends.append)
        except Problem:
            if not ends:
                raise
        return ends

    # 현재 파서가 요구한 터미널 문맥에서만 단위·토큰 트리 등 특수 표기를 소비한다.
    def _match(self, terminal, pos):
        if pos >= len(self.text):
            return None
        if terminal == "UCUM":
            return self.unit(pos) if self.text[pos] == "[" else None
        token = self.lexer.token(pos)
        if terminal.startswith("@"):
            return token.end if terminal[1:] == token.text else None
        if terminal == "IDENT":
            return token.end if token.kind == "word" and token.text not in self.grammar.keywords else None
        if terminal == "NUMBER_LITERAL" and token.kind in ("INT", "FLOAT"):
            following = self.lexer.skip(token.end)
            stop = self.unit(following) if self.text.startswith("[", following) else token.end
            self.parse("numeric_literal", pos, stop, self.grammar.numbers)
            return stop
        if terminal == "TYPE_CLOSE" and token.text in (">", ">=", ">>", ">>="):
            return pos + 1
        if terminal == "BORROW_AMP" and token.text in ("&", "&&"):
            return pos + 1
        if terminal == "TUPLE_INDEX":
            if token.kind == "INT":
                return token.end
            digits = re.match(DIGITS, self.text[pos:token.end])
            return pos + digits.end() if digits else None
        if terminal == "LET_ELSE" and token.text == "else":
            previous = self.previous.get(pos)
            if previous is not None and self.text[previous - 1] != "}":
                return token.end
            return None
        if terminal == "TOKEN":
            return self.lexer.token_tree(pos)
        if token.kind == terminal:
            return token.end
        return None

    def unit(self, begin):
        if begin in self.units:
            result = self.units[begin]
            if isinstance(result, Problem):
                raise result
            return result
        try:
            result = self._unit(begin)
        except Problem as problem:
            self.units[begin] = problem
            raise
        self.units[begin] = result
        return result

    def _unit(self, begin):
        text = self.text
        pos, depth = begin, 0
        while pos < len(text):
            c = text[pos]
            if c == "{":
                close = text.find("}", pos + 1)
                if close < 0:
                    raise Problem(pos, "unterminated UCUM annotation")
                pos = close
            elif c == "[":
                depth += 1
            elif c == "]":
                depth -= 1
                if depth == 0:
                    break
            pos += 1
        if pos == len(text):
            raise Problem(begin, "unterminated unit annotation")
        end = pos + 1

        def match(symbol, offset):
            at = begin + offset
            if at >= end:
                return None
            stop = None
            if symbol.startswith("@"):
                if text.startswith(symbol[1:], at):
                    stop = at + len(symbol) - 1
            elif symbol == "UNIT_ANNOT" and text[at] == "{":
                close = text.find("}", at + 1, end)
                if close >= 0 and all(ord(c) < 128 for c in text[at + 1:close]):
                    stop = close + 1
            else:
                regex = {"UNIT_SYM": UNIT_WORD, "UNIT_EXP": UNIT_POWER, "UNIT_FACTOR": UNIT_FACTOR}.get(symbol)
                if regex:
                    m = regex.match(text, at, end)
                    if m:
                        stop = m.end()
            if stop is None or stop > end:
                return None
            while stop < end and text[stop].isspace():
                stop += 1
            return stop - begin

        try:
            self.grammar.units.parse("unit_annot", end - begin, match)
        except ParseError as problem:
            raise Problem(begin + problem.position, "invalid UCUM unit syntax") from None
        return end
