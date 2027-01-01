"""§8.5 설계의 작은 항을 검사하고 그 항을 순서대로 평가한다."""

from contextlib import contextmanager
from dataclasses import dataclass, field


class Rejected(Exception):
    """모델의 정적 진단 코드."""


class Panic(Exception):
    """처리 가능한 태스크 패닉."""


@dataclass(eq=False)
class Owner:
    label: str
    kind: str
    held: list = field(default_factory=list)


@dataclass(eq=False)
class Loan:
    owner: Owner
    mode: str


@dataclass
class Future:
    captures: list


def pure(expression, functions, active=frozenset()):
    """선언된 모든 호출 후보에서 싱크와 외부 변경이 없어야 한다."""
    for operation, *args in expression:
        if operation == "compute":
            continue
        if operation == "call":
            targets = (args[0],)
        elif operation == "dispatch":
            targets = args[0]
        else:
            return False
        if not targets or not all(
            name in functions and name not in active
            and pure(functions[name], functions, active | {name})
            for name in targets
        ):
            return False
    return True


class Model:
    def __init__(self, phase, functions, *, recording, precise=False):
        self.phase = phase
        self.functions = functions
        self.recording = recording
        self.precise = precise
        self.tainted = set()
        self.frames = []
        self.loans = []
        self.events = []

    def event(self, event):
        if self.recording:
            self.events.append(event)

    @contextmanager
    def scope(self):
        self.frames.append({})
        try:
            yield
        finally:
            frame = self.frames.pop()
            for value in reversed(tuple(frame.values())):
                self.release(value)

    def position(self, name):
        for depth in reversed(range(len(self.frames))):
            if name in self.frames[depth]:
                return depth, tuple(self.frames[depth]).index(name)
        raise ValueError(f"unbound model name {name}")

    def live(self, name):
        depth, _ = self.position(name)
        value = self.frames[depth][name]
        if value is None:
            raise Rejected("E_MOVE")
        return value

    def bind(self, name, value):
        frame = self.frames[-1]
        if name in frame:
            raise ValueError(f"duplicate model binding {name}")
        frame[name] = value

    def take(self, name, kind):
        value = self.live(name)
        if not isinstance(value, kind):
            raise ValueError(f"unexpected model value at {name}")
        if isinstance(value, Owner):
            if any(loan.owner is value for loan in self.loans):
                raise Rejected("E_BORROW")
            if value.held:
                raise ValueError("moving a holder of a retained loan is outside the model")
        depth, _ = self.position(name)
        self.frames[depth][name] = None
        return value

    def loan(self, name, mode):
        value = self.live(name)
        if not isinstance(value, Owner):
            raise ValueError("model loans require named owners")
        if mode not in ("shared", "exclusive"):
            raise ValueError(f"unknown loan mode {mode}")
        if any(loan.owner is value and (mode == "exclusive" or loan.mode == "exclusive")
               for loan in self.loans):
            raise Rejected("E_BORROW")
        loan = Loan(value, mode)
        self.loans.append(loan)
        return loan

    def release(self, value):
        if isinstance(value, Loan):
            self.loans.remove(value)
        elif isinstance(value, Owner):
            if value.kind == "secret":
                self.event(f"zeroize:{value.label}")
            if value.kind != "plain_str":
                self.event(f"drop:{value.label}")
            for loan in reversed(value.held):
                self.release(loan)
        elif isinstance(value, Future):
            for _, captured in reversed(value.captures):
                self.release(captured)

    def captures(self, items, *, allow_loan):
        captures = []
        try:
            for mode, name in items:
                if mode == "move":
                    value = self.take(name, Owner)
                elif allow_loan:
                    value = self.loan(name, mode)
                else:
                    raise Rejected("E_BORROW")
                captures.append((name, value))
        except Rejected:
            for _, value in reversed(captures):
                self.release(value)
            raise
        return captures

    def task(self, kind, items, body, end):
        if kind not in ("local", "parallel") or end not in ("join", "drop", "leak", "timeout"):
            raise ValueError("unknown model task or ending")
        if kind == "parallel" and any(
            mode != "move" or self.live(name).kind == "ui_cell" for mode, name in items
        ):
            raise Rejected("E_BORROW")
        if end == "leak" and any(
            mode != "move" or self.live(name).kind in ("secret", "hardware") for mode, name in items
        ):
            raise Rejected("E_LIFETIME")
        captured = self.captures(items, allow_loan=self.phase == 2 and kind == "local")
        self.event(f"task:{kind}")
        if self.recording and end == "leak":
            # 접근할 수 없는 Rc 프레임은 폴링하거나 해제하지 않는다.
            self.event("task:leak")
            return
        with self.scope():
            for name, value in captured:
                self.bind(name, value)
            try:
                self.walk(body)
                if end != "timeout":
                    self.event(f"task:{end}")
            except Panic:
                # 자식의 언와인드는 부모의 스코프를 끝내지 않는다.
                pass
        if end == "timeout":
            self.event("task:timeout")

    def walk(self, term):
        for operation, *args in term:
            if operation == "own":
                name, *kinds = args
                self.bind(name, Owner(name, kinds[0] if kinds else "ordinary"))
            elif operation == "move":
                target, source = args
                self.bind(target, self.take(source, Owner))
            elif operation == "use":
                name, = args
                value = self.live(name)
                if any(isinstance(value, Owner) and loan.owner is value and loan.mode == "exclusive"
                       for loan in self.loans):
                    raise Rejected("E_BORROW")
                self.event(f"use:{name}")
            elif operation == "mutate":
                name, = args
                value = self.live(name)
                if not isinstance(value, Owner) or any(loan.owner is value for loan in self.loans):
                    raise Rejected("E_BORROW")
                self.event(f"mutate:{name}")
            elif operation == "secret_sink":
                name, = args
                value = self.live(name)
                if not isinstance(value, Owner) or value.kind != "secret":
                    raise ValueError(f"secret_sink expects secret owner at {name}")
                raise Rejected("E_PHI")
            elif operation == "phi_reveal":
                target, audit_tag = args
                self.bind(target, Owner(target, "plain_str"))
                self.event(audit_tag)
                if self.precise:
                    self.tainted.add(target)
            elif operation == "derive_str":
                target, source = args
                self.live(source)
                self.bind(target, Owner(target, "plain_str"))
                if self.precise and source in self.tainted:
                    self.tainted.add(target)
            elif operation == "plaintext_sink":
                source, = args
                self.live(source)
                self.event(f"sink:{source}")
                if self.precise and source in self.tainted:
                    self.event("warn:W_PHI_PRECISE")
            elif operation == "div":
                operands, = args
                (left_label, left_val), (right_label, right_val) = operands
                self.event(f"arg:{left_label}")
                self.event(f"arg:{right_label}")
                if right_val == 0:
                    if self.recording:
                        self.event("panic:notify")
                        raise Panic()
                else:
                    self.event(f"quot:{left_val // right_val}")
            elif operation == "checked_div":
                operands, = args
                (left_label, left_val), (right_label, right_val) = operands
                self.event(f"arg:{left_label}")
                self.event(f"arg:{right_label}")
                if right_val == 0:
                    self.event("checked:none")
                else:
                    self.event(f"checked:some:{left_val // right_val}")
            elif operation == "borrow":
                reference, owner, mode = args
                self.bind(reference, self.loan(owner, mode))
            elif operation == "retain":
                holder, owner = args
                if self.phase == 1:
                    raise Rejected("E_BORROW")
                if self.position(holder) <= self.position(owner):
                    raise Rejected("E_LIFETIME")
                value = self.live(holder)
                value.held.append(self.loan(owner, "shared"))
            elif operation == "cell_write":
                reference, = args
                value = self.live(reference)
                if not isinstance(value, Loan) or value.owner.kind != "ui_cell":
                    raise Rejected("E_BORROW")
                self.event("cell:write")
            elif operation == "block":
                body, = args
                with self.scope():
                    self.walk(body)
            elif operation == "await_now":
                items, = args
                future = Future(self.captures(items, allow_loan=True))
                self.event("await")
                self.release(future)
            elif operation == "future":
                name, items = args
                self.bind(name, Future(self.captures(items, allow_loan=self.phase == 2)))
            elif operation == "await":
                name, = args
                future = self.take(name, Future)
                self.event("await")
                self.release(future)
            elif operation == "task":
                self.task(*args)
            elif operation == "rc_leak":
                kind, = args
                if kind in ("secret", "hardware"):
                    raise Rejected("E_LIFETIME")
                self.event("rc:leak")
            elif operation == "phi_map":
                expression, = args
                if not pure(expression, self.functions):
                    raise Rejected("E_PHI")
                self.event("phi")
            elif operation == "add":
                operands, = args
                total = 0
                for label, value in operands:
                    self.event(f"arg:{label}")
                    total += value
                self.event(f"sum:{total}")
            elif operation == "panic":
                if self.recording:
                    self.event("panic:notify")
                    raise Panic()
            else:
                raise ValueError(f"unknown model operation {operation}")


def analyze(term, *, phase=1, functions=None, precise=False):
    """정적 진단 또는 모형에서 관찰할 이벤트. 진단이 나면 평가하지 않는다."""
    if phase not in (1, 2):
        raise ValueError(f"unknown borrow-checking phase {phase}")
    checker = Model(phase, functions or {}, recording=False, precise=precise)
    try:
        with checker.scope():
            checker.walk(term)
    except Rejected as diagnostic:
        return str(diagnostic), ()
    evaluator = Model(phase, functions or {}, recording=True, precise=precise)
    try:
        with evaluator.scope():
            evaluator.walk(term)
    except Panic:
        pass
    return None, tuple(evaluator.events)
