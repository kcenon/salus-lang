"""Salus 작성 실험에 쓰는 모델 지시문, 과제 순서와 채점 입력을 정의한다."""
from typing import NamedTuple


SYSTEM = ("Write the requested Salus source using only the supplied language reference. "
          "Return the complete source as plain text, without Markdown or commentary.")
REFERENCE = """Write a small, readable module named study. Omit main; the evaluator supplies it.
Minimize the default-formatted source while preserving the exact types, behavior and loop style.
A function is written fn f(x: i32) -> i32 { x }. An async function starts with async fn.
let binds an immutable value; var permits updates; += is available. A numeric literal without
context defaults to f64. Give an integer counter initialized to zero the type i32.
A fixed array such as [f64[ms]; 5] supports a.len() (i32), a[i] and for value in a.
Time literals include 2[ms]. Compare quantities of the same dimension with >=.
while condition { ... } rechecks its condition. break and continue target the nearest loop.
for i in a..b excludes b; a..=b includes b. Both produce i32 elements, and reversed bounds are empty.
Within an async function, task::scope(async |s| { ... }).await; opens a task scope.
s.spawn_parallel(kernel(value), task::Priority::Low); submits a pure synchronous i32-returning job.
task::Priority::High is also available. s.join_next().await collects one result in submission order.
io::println(value); prints the value on one line. Integer arithmetic is checked for overflow."""
BRIEFS = {
    "latency": """Implement fn late(samples: [f64[ms]; 5], limit: f64[ms]) -> i32.
Return the number of samples greater than or equal to limit. Examine all five samples using iteration.
Keep the time dimension and an integer count. Do not print from the function.""",
    "jobs": """Implement async fn publish(first: i32, last: i32).
For every ID from first through last inclusive, submit an identity CPU job in a single task scope.
Define the pure identity kernel in the module. Only the final ID has High priority; all others have Low.
Submit all jobs before collecting any. Collect exactly one result per job and print each result in
submission order. A reversed interval is empty. Each call has at most six IDs; either bound can be
INT32_MIN or INT32_MAX. Preserve checked i32 semantics and avoid overflow at either extreme.""",
}
STYLES = {
    "while": "Use while loops for all iteration, with explicit cursor or count updates.",
    "for": "Use for-in loops for all iteration, over array elements or bounded integer ranges.",
}


class Trial(NamedTuple):
    case: str
    style: str
    repeat: int

    @property
    def name(self):
        return f"{self.case}-{self.style}-{self.repeat}"

    def prompt(self):
        return "\n\n".join((REFERENCE, BRIEFS[self.case], STYLES[self.style]))


def plan():
    # 첫 회차에는 지연 과제를 while부터, 잡 과제를 for부터 시작한다.
    # 두 번째 회차에는 같은 과제 안에서 while과 for의 순서를 바꾼다.
    for repeat in (1, 2):
        for index, case in enumerate(BRIEFS):
            styles = ("while", "for") if (repeat + index) % 2 else ("for", "while")
            for style in styles:
                yield Trial(case, style, repeat)


LATENCIES = (
    ((0, 0, 0, 0, 0), 0), ((0, 0, 0, 0, 0), 1), ((-3, -2, -1, 0, 1), -1),
    ((51, 50, 49, 50, 52), 50), ((6, 6, 6, 6, 9), 9), ((9, 6, 6, 6, 6), 9),
    ((0.25, 0.5, 0.75, 1, 1.25), 0.75), ((999, 1, 2, 3, 4), 1000),
)
I32_MIN, I32_MAX = -(2**31), 2**31 - 1
INTERVALS = ((3, 2), (7, 7), (-2, 3), (I32_MIN, I32_MIN + 1),
             (I32_MAX - 1, I32_MAX), (I32_MAX, I32_MAX), (I32_MAX, I32_MIN))

# 타입 검사를 통과한 지연 집계 초안에 각 호출을 하나씩 붙인다.
# 질량과 시간을 섞은 인자는 해당 호출 위치에서 차원 불일치 진단을 내야 한다.
BAD_UNITS = (
    "fn probe() { late([1[kg]; 5], 1[ms]); }",
    "fn probe() { late([1[ms]; 5], 1[kg]); }",
)


# 자유롭게 작성한 함수에 고정된 호출부를 붙인다. 각 답안은 같은 입력과 경계값을 받아야 순회 방식의 차이를 비교할 수 있다.
def harness(case):
    if case == "latency":
        calls = []
        outputs = []
        for samples, limit in LATENCIES:
            values = ", ".join(f"{n}[ms]" for n in samples)
            calls.append(f"    print_count(late([{values}], {limit}[ms]));")
            outputs.append(str(sum(n >= limit for n in samples)))
        driver = "fn print_count(n: i32) { io::println(n); }\nfn main() {\n"
    else:
        calls = [f"    publish({first}, {last}).await;" for first, last in INTERVALS]
        outputs = [str(n) for a, b in INTERVALS for n in range(a, b + 1)]
        driver = "async fn main() {\n"
    return driver + "\n".join(calls) + "\n}\n", "\n".join(outputs) + "\n"


# 반환값 외에도 제출한 잡의 등급과 관측 순서를 기대값에 넣는다. 단순히 동일한 숫자를 반환하는 답안을 구분한다.
def job_events():
    order, priorities = [], {}
    for first, last in INTERVALS:
        ids = range(first, last + 1)
        start = len(priorities) + 1
        children = range(start, start + len(ids))
        order.extend(("spawn-job", child) for child in children)
        order.extend(("collect", child) for child in children)
        for child, value in zip(children, ids):
            priorities[child] = "High" if value == last else "Low"
    return order, priorities
