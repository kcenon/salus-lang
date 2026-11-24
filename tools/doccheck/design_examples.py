"""문서 스니펫을 감싸고 파서 오류를 물리적 소스 위치로 되돌려 매핑한다."""

import bisect
from typing import NamedTuple, Optional

from design_lexer import Problem
from design_syntax import DesignGrammar, Source
from ebnf import GrammarError


def _file(grammar, pieces):
    # (text, original start)는 삽입된 텍스트를 고정하기 위해 음수 시작값 ~offset을 사용한다.
    text = "".join(part for part, _ in pieces)
    try:
        Source(grammar, text, doc=True).parse("file")
    except Problem as error:
        position = error.offset
        for part, start in pieces:
            if position < len(part):
                break
            position -= len(part)
        else:
            part, start = pieces[-1]
            position = len(part)
        offset = ~start if start < 0 else start + position
        raise Problem(offset, str(error)) from None


def _top_level(source):
    """import를 옮겨도 깨진 코드가 이어 붙지 않도록 문법적 문장 경계를 사용한다."""
    pos = 0
    imports, tails = [], []
    while True:
        tails.extend(source.prefix_ends("doc#statements", pos))
        begin = tails[-1]
        if not source.text.startswith("import", begin) or source.lexer.token(begin).text != "import":
            return imports, tails
        pos = source.prefix_ends("import_decl", begin)[-1]
        imports.append((begin, source.previous[pos]))  # 세미콜론 뒤의 주석은 제자리에 둔다


class Layout(NamedTuple):
    wrapper: str
    value_tail: bool
    hoisted_imports: int
    pieces: list  # (text, original offset), or a negative anchor for synthetic text
    module: Optional[str] = None
    tail_offset: Optional[int] = None


# 완전한 모듈·선언 조각·함수 본문을 각각 맞는 문법 시작점에 넣는다. 문서에 생략된 바깥 구조만 보충한다.
def snippet_layout(grammar, snippet):
    text = "\n".join(snippet.lines)
    doc = snippet.kind == "block"
    source = Source(grammar, text, doc=doc)
    if not doc:
        source.parse("file")
        return Layout("file", False, 0, [(text, 0)])

    module = [("module __doc;\n", ~0)]
    pos = source.lexer.skip(0)
    first = source.lexer.token(pos)
    if first.text == "#![":
        while source.lexer.token(pos).text == "#![":
            pos = source.prefix_ends("inner_attr", pos)[-1]
        module = [(text[:pos], 0), ("\nmodule __doc;\n", ~pos)]
    header = source.lexer.token(pos)
    if header.text == "module":
        source.parse("file")
        name = []
        token = source.lexer.token(source.lexer.skip(header.end))
        while token.text != ";":
            name.append(token.text)
            token = source.lexer.token(source.lexer.skip(token.end))
        return Layout("file", False, 0, [(text, 0)], "".join(name))
    if first.text == "#![":
        # 모듈 자체의 속성을 옮긴 뒤에도 모든 좌표를 보존한다.
        text = "".join("\n" if c == "\n" else " " for c in text[:pos]) + text[pos:]
        source = Source(grammar, text, doc=True)
    # 유효한 모듈 조각은 큰 항목을 포함하더라도 재배치할 필요가 없다.
    try:
        _file(grammar, module + [(text, 0)])
        return Layout("module", False, 0, module + [(text, 0)])
    except Problem as error:
        module_error = error

    imports, tails = _top_level(source)
    body = list(text)
    for begin, end in imports:
        module.extend([(text[begin:end], begin), ("\n", ~end)])
        for i in range(begin, end):
            if body[i] != "\n":
                body[i] = " "
    body = "".join(body)
    if imports:
        try:
            _file(grammar, module + [(body, 0)])
            return Layout("module", False, len(imports), module + [(body, 0)])
        except Problem as error:
            module_error = error

    function = module + [("async fn __example() -> Result<_> {\n", ~0)]
    end = len(text)
    try:
        _file(grammar, function + [(body, 0), ("\n}", ~end)])
    except Problem as error:
        raise max([module_error, error], key=lambda item: item.offset)

    remaining = Source(grammar, body, doc=True)
    for tail in reversed(tails):
        start = remaining.lexer.skip(tail)
        if start >= end:
            continue
        try:
            while remaining.lexer.token(start).text == "#[":
                start = remaining.prefix_ends("outer_attr", start)[-1]
            remaining.parse("expr", start)
            _file(grammar, function + [(body[:start], 0), ("Ok(", ~start),
                                       (body[start:], start), ("\n)\n}", ~end)])
            return Layout("async-body", True, len(imports), module + [(body, 0)], tail_offset=start)
        except Problem:
            continue
    _file(grammar, function + [(body, 0), ("\nOk(())\n}", ~end)])
    return Layout("async-body", False, len(imports), module + [(body, 0)])


def parse_snippet(grammar, snippet):
    layout = snippet_layout(grammar, snippet)
    return layout.wrapper, layout.value_tail, layout.hoisted_imports


# 감싼 예제의 파서 위치를 원본 Markdown의 물리 행·열로 돌려 편집자가 그대로 원인을 찾을 수 있게 한다.
def coordinates(snippet, offset):
    starts = [0]
    for line in snippet.lines[:-1]:
        starts.append(starts[-1] + len(line) + 1)
    row = bisect.bisect_right(starts, offset) - 1
    prefix = snippet.column_offsets[row] if snippet.column_offsets else 0
    return snippet.line + row, 1 + prefix + offset - starts[row]


def check(root, snippets):
    grammar_path = "spec/grammar.ebnf"
    items, errors = [], []
    stats = {"grammar": grammar_path, "checked": 0, "passed": 0, "items": items}
    try:
        grammar = DesignGrammar((root / grammar_path).read_text(encoding="utf-8"))
    except GrammarError as error:
        return stats, [dict(path=grammar_path, line=error.line, column=error.column,
                            code="design-grammar", message=error.message)]
    for snippet in snippets:
        item = {"path": snippet.path, "line": snippet.line, "kind": snippet.kind}
        try:
            wrapper, tail, imports = parse_snippet(grammar, snippet)
            item.update(status="pass", wrapper=wrapper, value_tail=tail, hoisted_imports=imports)
            stats["passed"] += 1
        except Problem as error:
            line, column = coordinates(snippet, error.offset)
            item["status"] = "fail"
            errors.append(dict(path=snippet.path, line=line, column=column,
                               code="design-syntax", message=str(error)))
        stats["checked"] += 1
        items.append(item)
    return stats, errors
