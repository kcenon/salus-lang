"""Contextual tokenization for the design grammar. Positions are Unicode character offsets."""

import re
from typing import NamedTuple


class Problem(ValueError):
    def __init__(self, offset, message):
        super().__init__(message)
        self.offset = offset


class Token(NamedTuple):
    kind: str
    text: str
    end: int


DIGITS = r"[0-9][0-9_]*"
EXPONENT = r"[eE][+-]?[0-9]+"
NUMBER = re.compile(r"0x[0-9A-Fa-f][0-9A-Fa-f_]*|0b[01][01_]*|"
                    + DIGITS + r"(?:\." + DIGITS + r")?(?:" + EXPONENT + r")?")
FORMAT = re.compile(r"(?:.?[<>^])?[+-]?(?:" + DIGITS + r")?(?:\." + DIGITS + r")?")
HEX = re.compile(r"[0-9A-Fa-f]+")
# Operators are indivisible in ordinary expression context. Type closers and prefix
# borrows request part of a token through their own grammar productions.
OPERATORS = ("#![", "<<=", ">>=", "..=", "...", "#[", "::", "->", "=>", "?.", "??",
             "||", "&&", "|>", "<<", ">>", "==", "!=", "<=", ">=", "+=", "-=",
             "*=", "/=", "%=", "&=", "|=", "^=", "..")
OPEN = {"(": ")", "[": "]", "#[": "]", "#![": "]", "{": "}"}
CLOSE = frozenset(OPEN.values())


class Lexer:
    def __init__(self, text, expression_ends, keywords):
        self.text = text
        self.expression_ends = expression_ends
        self.keywords = keywords
        self.tokens = {}
        self.errors = {}
        self.trivia = {}

    def skip(self, start):
        if start in self.trivia:
            return self.trivia[start]
        text, pos = self.text, start
        while pos < len(text):
            if text[pos].isspace():
                pos += 1
            elif text.startswith("//", pos):
                end = text.find("\n", pos + 2)
                pos = len(text) if end == -1 else end + 1
            elif text.startswith("/*", pos):
                opening, level = pos, 1
                pos += 2
                while level:
                    delimiter = COMMENT_DELIMITER.search(text, pos)
                    if not delimiter:
                        raise Problem(opening, "unterminated block comment")
                    level += 1 if delimiter[0] == "/*" else -1
                    pos = delimiter.end()
            else:
                break
        self.trivia[start] = pos
        return pos

    def token(self, pos):
        if pos in self.errors:
            raise self.errors[pos]
        if pos not in self.tokens:
            try:
                self.tokens[pos] = self._read(pos)
            except Problem as error:
                self.errors[pos] = error
                raise
        return self.tokens[pos]

    def _read(self, pos):
        text = self.text
        if pos >= len(text):
            return Token("end", "", pos)
        ch, end = text[pos], pos + 1
        if text.startswith('f"', pos):
            try:
                end = self._string(pos + 1, True)
            except RecursionError:
                raise Problem(pos, "format expression nesting exceeds the parser call limit") from None
            kind = "FSTRING"
        elif ch == '"':
            end, kind = self._string(pos, False), "STRING"
        elif ch == "'":
            if end >= len(text) or text[end] in "\n\r'":
                raise Problem(pos, "expected a character or lifetime after the quote")
            char_end = self._escape(end) if text[end] == "\\" else end + 1
            if text.startswith("'", char_end):
                end, kind = char_end + 1, "CHAR"
            elif text[end].isidentifier():
                name_start = end
                end, kind = self._identifier(name_start), "LIFETIME"
                if text[name_start:end] in self.keywords:
                    raise Problem(name_start, "reserved keyword in lifetime name")
            else:
                raise Problem(pos, "expected one character and a closing quote")
        elif ch.isidentifier():
            end, kind = self._identifier(pos), "word"
        elif "0" <= ch <= "9":
            end = NUMBER.match(text, pos).end()
            number = text[pos:end]
            decimal = not number.startswith(("0x", "0b"))
            kind = "FLOAT" if decimal and ("." in number or "e" in number.lower()) else "INT"
        else:
            op = next((op for op in OPERATORS if text.startswith(op, pos)), ch)
            end, kind = pos + len(op), "punct"
        return Token(kind, text[pos:end], end)

    def _identifier(self, pos):
        pos += 1
        while pos < len(self.text) and ("a" + self.text[pos]).isidentifier():
            pos += 1
        return pos

    def _escape(self, pos):
        text = self.text
        if pos + 1 < len(text) and text[pos + 1] in "nrt\\\"'0":
            return pos + 2
        if text.startswith("\\u{", pos):
            number = HEX.match(text, pos + 3)
            if number and text.startswith("}", number.end()):
                digits = number[0].lstrip("0") or "0"
                if len(digits) <= 6:
                    value = int(digits, 16)
                    if value <= 0x10ffff and not 0xd800 <= value <= 0xdfff:
                        return number.end() + 1
        raise Problem(pos, "invalid escape sequence in literal")

    def _string(self, opening, formatted):
        text, pos = self.text, opening + 1
        while pos < len(text):
            ch = text[pos]
            if ch == '"':
                return pos + 1
            if ch == "\\":
                pos = self._escape(pos)
            elif formatted and text.startswith(("{{", "}}"), pos):
                pos += 2
            elif formatted and ch == "{":
                pos = self._hole(pos)
            elif formatted and ch == "}":
                raise Problem(pos, "unmatched '}' in format string")
            else:
                pos += 1
        raise Problem(opening, "unterminated string literal")

    def _hole(self, opening):
        # The expression grammar decides where the hole can end. Braces inside
        # a UCUM annotation and colons in closures or named arguments stay inside it.
        text = self.text
        ends = self.expression_ends(opening + 1)
        for pos in reversed(ends):
            if text.startswith("}", pos):
                return pos + 1
            if text.startswith(":", pos) and not text.startswith("::", pos):
                stop = FORMAT.match(text, pos + 1).end()
                if text[stop:stop + 1].isidentifier():
                    tail = self._identifier(stop)
                    if text[stop:tail] in self.keywords:
                        continue
                    stop = tail
                if text.startswith("}", stop):
                    return stop + 1
        raise Problem(ends[-1], "expected '}' or a format specifier after the expression")

    def token_tree(self, start):
        """One balanced macro token tree, including nested strings or groups."""
        first = self.token(start)
        if first.kind == "end" or first.text in CLOSE:
            return None
        stack = [OPEN[first.text]] if first.text in OPEN else []
        end = first.end
        while stack:
            pos = self.skip(end)
            token = self.token(pos)
            if token.kind == "end":
                raise Problem(pos, "unterminated macro token tree")
            if token.text in OPEN:
                stack.append(OPEN[token.text])
            elif token.text in CLOSE and stack.pop() != token.text:
                raise Problem(pos, "mismatched delimiter in macro token tree")
            end = token.end
        return end


COMMENT_DELIMITER = re.compile(r"/\*|\*/")
