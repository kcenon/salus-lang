"""Translate typed Cell terms into Salus without invoking the model."""

from cases import VOID


def parameters(params):
    return ", ".join(f"{name}: {type_name}" for name, type_name in params)


def expression(term, depth):
    if type(term) is bool:
        return "true" if term else "false"
    if type(term) is int:
        return f"({term} as i32)"
    operation, *args = term
    if operation == "name":
        return args[0]
    if operation == "cell":
        return f"Cell::new({expression(args[0], depth)})"
    if operation == "read":
        return f"{args[0]}.get()"
    if operation == "address":
        return f"&{args[0]}"
    if operation in ("plus", "equal"):
        operator = "+" if operation == "plus" else "=="
        left, right = (expression(arg, depth) for arg in args)
        return f"({left} {operator} {right})"
    if operation == "call":
        target, operands = args
        return f"{target}({', '.join(expression(arg, depth) for arg in operands)})"
    if operation == "closure":
        params, body = args
        return "\n".join((f"move |{parameters(params)}| {{", *statements(body, depth + 1), "    " * depth + "}"))
    raise ValueError(f"unsupported Cell translation: {operation}")


def statements(body, depth=1):
    indent = "    " * depth
    for operation, *args in body:
        if operation in ("let", "var"):
            name, value = args
            yield f"{indent}{operation} {name} = {expression(value, depth)};"
        elif operation == "assign":
            name, value = args
            yield f"{indent}{name} = {expression(value, depth)};"
        elif operation == "set":
            name, value = args
            yield f"{indent}{name}.set({expression(value, depth)});"
        elif operation == "block":
            yield indent + "{"
            yield from statements(args[0], depth + 1)
            yield indent + "}"
        elif operation in ("observe", "assert"):
            target = "io::println" if operation == "observe" else "assert"
            yield f"{indent}{target}({expression(args[0], depth)});"
        elif operation in ("tail", "discard"):
            suffix = ";" if operation == "discard" else ""
            yield f"{indent}{expression(args[0], depth)}{suffix}"
        else:
            raise ValueError(f"unsupported Cell translation: {operation}")


def source(program):
    lines = ["module model.cell_comparison;", ""]
    for fn in program.functions:
        result = "" if fn.result == VOID else f" -> {fn.result}"
        lines.extend((f"fn {fn.name}({parameters(fn.params)}){result} {{", *statements(fn.body), "}", ""))
    lines.extend(("fn main() {", *statements(program.main), "}", ""))
    return "\n".join(lines)
