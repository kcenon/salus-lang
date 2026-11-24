"""생성한 소스를 컴파일하지 않고 타입이 있는 작은 Cell 항을 실행한다."""

from contextlib import contextmanager
from dataclasses import dataclass
from typing import Optional

from cases import BOOL, CELL, I32, REF, VOID, Function


class Rejected(Exception):
    """타입이 있는 항을 검사하는 모델의 규칙이 프로그램을 거부했다."""


class GuardPanic(Exception):
    """타입이 올바른 술어를 평가한 결과가 거짓이었다."""


@dataclass(eq=False)
class Cell:
    integer: int


@dataclass
class MutableScalar:
    integer: int


@dataclass(frozen=True)
class Reference:
    cell: Cell


@dataclass(frozen=True)
class CapturedCell:
    cell: Cell


@dataclass(frozen=True)
class Closure:
    implementation: Function
    environment: dict


@dataclass(frozen=True)
class Result:
    rule: Optional[str]
    stdout: str = ""
    panicked: bool = False


MOVED = object()


def kind(value):
    if type(value) is bool:
        return BOOL
    if type(value) is int:
        return I32
    if isinstance(value, Cell):
        return CELL
    if isinstance(value, Reference):
        return REF
    if value is None:
        return VOID
    raise ValueError(f"unsupported value in typed term: {value!r}")


def placeholder(type_name):
    return {I32: lambda: 0, BOOL: lambda: False, CELL: lambda: Cell(0),
            REF: lambda: Reference(Cell(0))}[type_name]()


def require(value, expected):
    if kind(value) != expected:
        raise Rejected("argument-type")
    return value


def expression_names(expr):
    if isinstance(expr, (int, bool)):
        return set()
    operation, *args = expr
    if operation in ("name", "read", "address"):
        return {args[0]}
    if operation == "call":
        return {args[0]}.union(*(expression_names(arg) for arg in args[1]))
    if operation in ("plus", "equal", "cell"):
        return set().union(*(expression_names(arg) for arg in args))
    raise ValueError(f"unsupported nested expression in closure: {operation}")


def free_names(body, bound):
    """각 문장에서 사용하는 이름 중 그 문장 전에 이미 스코프에 들어온 바인딩을 뺀다."""
    names = set()
    bound = set(bound)
    for operation, *args in body:
        if operation in ("let", "var"):
            names.update(expression_names(args[1]) - bound)
            bound.add(args[0])
        elif operation == "block":
            names.update(free_names(args[0], bound))
        elif operation in ("set", "assign"):
            names.update(({args[0]} | expression_names(args[1])) - bound)
        elif operation in ("tail", "assert", "observe", "discard"):
            names.update(expression_names(args[0]) - bound)
        else:
            raise ValueError(f"unsupported statement in closure: {operation}")
    return names


class Machine:
    def __init__(self, functions, *, checking):
        self.functions = {fn.name: fn for fn in functions}
        self.checking = checking
        self.activations = [[{}]]
        self.pending_loans = []
        self.in_guard = False
        self.calls = []
        self.output = []

    @contextmanager
    def frame(self, bindings):
        scope = self.activations[-1]
        scope.append(bindings)
        try:
            yield
        finally:
            scope.pop()

    def binding(self, name):
        return next((frame for frame in reversed(self.activations[-1]) if name in frame), None)

    def get(self, name):
        frame = self.binding(name)
        if frame is None:
            raise ValueError(f"unbound typed term name: {name}")
        value = frame[name]
        if value is MOVED:
            raise Rejected("owner-already-moved")
        return value.integer if isinstance(value, MutableScalar) else value

    def move(self, name, cell):
        refs = (value for call in self.activations for frame in call for value in frame.values())
        if any(isinstance(ref, Reference) and ref.cell is cell for ref in refs) or any(
            ref.cell is cell for ref in self.pending_loans
        ):
            raise Rejected("loan-owner-move")
        self.binding(name)[name] = MOVED
        return cell

    def place(self, name):
        value = self.get(name)
        if isinstance(value, (CapturedCell, Reference)):
            return value.cell
        return require(value, CELL)

    def make_closure(self, params, body):
        environment = {}
        for name in sorted(free_names(body, (name for name, _ in params))):
            if self.binding(name) is None:
                continue  # 이름이 있는 함수는 지역 환경 밖에서 찾는다.
            value = self.get(name)
            if isinstance(value, Reference):
                raise Rejected("borrowed-capture")
            if isinstance(value, Cell):
                value = CapturedCell(self.move(name, value))
            if not isinstance(value, CapturedCell) and type(value) not in (int, bool):
                raise ValueError(f"unsupported capture in typed term: {name}")
            environment[name] = value
        fn = Function("<closure>", params, None, body)
        if self.checking:
            # 새 저장소에서 정의의 타입을 검사한다. 호출하지 않은 클로저를 정의하는 것만으로
            # 캡처한 Cell이 바뀌어서는 안 된다.
            copy = {name: CapturedCell(Cell(value.cell.integer)) if isinstance(value, CapturedCell) else value
                    for name, value in environment.items()}
            previous_guard = self.in_guard
            self.in_guard = False
            try:
                self.invoke(fn, (placeholder(t) for _, t in params), copy)
            finally:
                self.in_guard = previous_guard
        return Closure(fn, environment)

    def invoke(self, fn, arguments, environment=None):
        if any(fn is active for active in self.calls):
            raise ValueError("recursion is outside the typed Cell model")
        local = dict(environment or {})
        local.update((name, require(value, t)) for (name, t), value in zip(fn.params, arguments))
        self.activations.append([local])
        self.calls.append(fn)
        try:
            result = self.statements(fn.body)
            return result if fn.result is None else require(result, fn.result)
        finally:
            self.calls.pop()
            self.activations.pop()

    def call(self, name, operands):
        if self.binding(name) is None:
            fn, environment = self.functions[name], None
        else:
            callback = self.get(name)
            fn, environment = callback.implementation, callback.environment
        if len(operands) != len(fn.params):
            raise Rejected("argument-type")
        held = len(self.pending_loans)
        try:
            arguments = []
            for expr, (_, expected) in zip(operands, fn.params):
                if (expected == REF and not isinstance(expr, (int, bool)) and expr[0] == "name"
                        and not isinstance(self.get(expr[1]), Reference)):
                    raise Rejected("explicit-borrow")
                value = require(self.expression(expr), expected)
                arguments.append(value)
                if isinstance(value, Reference):
                    self.pending_loans.append(value)
            return self.invoke(fn, arguments, environment)
        finally:
            del self.pending_loans[held:]

    def expression(self, expr):
        if isinstance(expr, (int, bool)):
            return expr
        operation, *args = expr
        if operation == "name":
            name, = args
            value = self.get(name)
            if isinstance(value, CapturedCell):
                raise Rejected("captured-owner-move")
            if isinstance(value, Cell):
                return self.move(name, value)
            if isinstance(value, Closure):
                raise Rejected("closure-value")
            return value
        if operation == "cell":
            return Cell(require(self.expression(args[0]), I32))
        if operation == "read":
            return self.place(args[0]).integer
        if operation == "address":
            owner = self.get(args[0])
            return Reference(owner.cell if isinstance(owner, CapturedCell) else require(owner, CELL))
        if operation == "plus":
            first, second = (require(self.expression(arg), I32) for arg in args)
            return first + second
        if operation == "equal":
            first, second = (require(self.expression(arg), I32) for arg in args)
            return first == second
        if operation == "call":
            return self.call(*args)
        if operation == "closure":
            return self.make_closure(*args)
        raise ValueError(f"unsupported expression in typed term: {operation}")

    def statements(self, body):
        for operation, *args in body:
            if operation in ("let", "var"):
                name, expr = args
                value = self.expression(expr)
                if operation == "var":
                    value = MutableScalar(require(value, I32))
                self.activations[-1][-1][name] = value
            elif operation == "assign":
                name, expr = args
                frame = self.binding(name)
                if frame is None or not isinstance(frame[name], MutableScalar):
                    raise ValueError("the typed terms only reassign var i32 bindings")
                frame[name].integer = require(self.expression(expr), I32)
            elif operation == "set":
                if self.in_guard:
                    raise Rejected("guard-cell-write")
                name, expr = args
                self.place(name).integer = require(self.expression(expr), I32)
            elif operation == "block":
                with self.frame({}):
                    self.statements(args[0])
            elif operation == "assert":
                previous_guard = self.in_guard
                self.in_guard = True
                try:
                    passed = require(self.expression(args[0]), BOOL)
                finally:
                    self.in_guard = previous_guard
                if not self.checking and not passed:
                    raise GuardPanic()
            elif operation == "observe":
                if self.in_guard:
                    raise Rejected("guard-output")
                integer = require(self.expression(args[0]), I32)
                if not self.checking:
                    self.output.append(f"{integer}\n")
            elif operation == "discard":
                self.expression(args[0])
            elif operation == "tail":
                return self.expression(args[0])
            else:
                raise ValueError(f"unsupported statement in typed term: {operation}")
        return None


def evaluate(program):
    """분기 없는 이 부분집합에서는 스칼라 값과 무관하게 타입을 검사할 수 있다."""
    checker = Machine(program.functions, checking=True)
    try:
        for fn in program.functions:
            checker.invoke(fn, (placeholder(type_name) for _, type_name in fn.params))
        checker.statements(program.main)
    except Rejected as diagnostic:
        return Result(str(diagnostic))

    runtime = Machine(program.functions, checking=False)
    try:
        runtime.statements(program.main)
    except GuardPanic:
        return Result(None, "".join(runtime.output), panicked=True)
    return Result(None, "".join(runtime.output))
