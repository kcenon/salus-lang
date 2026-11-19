"""Wrap documentation snippets and map parser errors back to the physical source."""

import bisect

from design_lexer import Problem
from design_syntax import DesignGrammar, Source
from ebnf import GrammarError


def _file(grammar, pieces):
    # (text, original start) uses a negative start ~offset to anchor inserted text.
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
    """Use grammatical statement boundaries so moving an import cannot join broken code."""
    pos = 0
    imports, tails = [], []
    while True:
        tails.extend(source.prefix_ends("doc#statements", pos))
        begin = tails[-1]
        if not source.text.startswith("import", begin) or source.lexer.token(begin).text != "import":
            return imports, tails
        pos = source.prefix_ends("import_decl", begin)[-1]
        imports.append((begin, source.previous[pos]))  # keep comments after the semicolon in place


def parse_snippet(grammar, snippet):
    text = "\n".join(snippet.lines)
    doc = snippet.kind == "block"
    source = Source(grammar, text, doc=doc)
    if not doc:
        source.parse("file")
        return "file", False, 0

    module = [("module __doc;\n", ~0)]
    pos = source.lexer.skip(0)
    first = source.lexer.token(pos)
    if first.text == "#![":
        while source.lexer.token(pos).text == "#![":
            pos = source.prefix_ends("inner_attr", pos)[-1]
        module = [(text[:pos], 0), ("\nmodule __doc;\n", ~pos)]
    if source.lexer.token(pos).text == "module":
        source.parse("file")
        return "file", False, 0
    if first.text == "#![":
        # Preserve all coordinates after moving the module's own attributes.
        text = "".join("\n" if c == "\n" else " " for c in text[:pos]) + text[pos:]
        source = Source(grammar, text, doc=True)
    # A valid module fragment needs no rearrangement, even if it contains large items.
    try:
        _file(grammar, module + [(text, 0)])
        return "module", False, 0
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
            return "module", False, len(imports)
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
            return "async-body", True, len(imports)
        except Problem:
            continue
    _file(grammar, function + [(body, 0), ("\nOk(())\n}", ~end)])
    return "async-body", False, len(imports)


def _coordinates(snippet, offset):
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
            line, column = _coordinates(snippet, error.offset)
            item["status"] = "fail"
            errors.append(dict(path=snippet.path, line=line, column=column,
                               code="design-syntax", message=str(error)))
        stats["checked"] += 1
        items.append(item)
    return stats, errors
