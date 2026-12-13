# G2 Candidate · Unary Negation of Minimum i32 Value

> **Language**: **English** | [한국어](README.ko.md)

This is a single technical pre-review item. It is not included in the current plan's 16 cases / 24 points. Whether to register it and its lower bound are decided in the [freeze procedure](../../../docs/prereg/g2-coverage.md#conditions-for-moving-to-formal-testing).

## Input, Schedule, and Expected Values

In [Salus source](unary-min-negation.sal), `main` passes the minimum `i32` value −2³¹ to `negate`. The `-` at line 11, column 18 applied to the parameter is the target `Unary` operation. Because the mathematical result 2³¹ exceeds the maximum `i32` value 2³¹−1, execution must abort with overflow before binding or returning the result. The schedule is `serial`. Call, panic, and cleanup occur within the same execution flow without tasks, clocks, or external input.

The cleanup order releases `inner` in the panicking `negate` first, then `outer` in the caller `main`. Both are observed exactly once on the same audit stream. `before-negation` is emitted, while `after-negation` and `after-call` are not executed. Standard output is empty on both engines and the exit status is 1. The terminal diagnostic is `E_RUNTIME` at 11:18 with ``i32 overflow in `-` ``.

| Observation | Location and Scope |
|---|---|
| `panic.integer-overflow` | Hit once at 11:18 on `-value` in `negate`. The VM records failure of unary i32 arithmetic under this ID, and the LLVM generator emits it on failure of the unary guard checking whether the input is `INT32_MIN`. The registered case `overflow-add` hits the same ID at a different site for binary `+`. [VM](../../../compiler/prototype/mir_vm.cpp) · [LLVM generator](../../../compiler/prototype/mir_llvm.cpp) |
| `mir.drop.unwind` and cleanup audit | `drop-inner` at creation site 9:17, followed by `drop-outer` at 17:17, once each. Normal return from destructors during unwinding may be observed. Normal results from `negate` and `main` do not appear. |

The existing [dual-engine arithmetic boundary tests](../../../tests/g2/test_engines.py) and [integer parity table](../../../tests/g2/test_engine_parity.py) verify the error site and diagnostic for negation. This candidate checks both the unary guard hit and the two drop effects across the call boundary against a single expected sequence. The existing measurer judges this ID by the binary case's site and diagnostic. If this candidate is registered, the judgment rules must be checked so they also cover the unary site and diagnostic. [Current measurement rules](../measure.py) · [Existing plan](../plan.json)

## Reproduction

Run from the repository root. Because audits, hits, and diagnostics for each run all go to the same standard error stream, their order is checked directly. Unexpected audits, extra hits, or normal results are also treated as failures.

```sh
make -C compiler/prototype
python3 -IB - <<'PY'
from pathlib import Path
import subprocess
import tempfile

salus = Path('compiler/prototype/build/salus').resolve()
source = Path('review/g2-coverage/candidates/unary-min-negation.sal').resolve()
flags = ['--trace-mir', '--trace-result']
expected = [
    'hit mir.bind 17:5',
    'hit mir.call 18:18',
    'hit mir.bind 9:5',
    'audit:before-negation',
    'hit panic.integer-overflow 11:18',
    'hit mir.drop.unwind 9:17',
    'audit:drop-inner',
    'hit mir.return 5:16',
    'hit mir.drop.unwind 17:17',
    'audit:drop-outer',
    'hit mir.return 5:16',
    f'{source}:11:18: [E_RUNTIME] i32 overflow in `-`',
]

subprocess.run([salus, 'check', source], check=True)
with tempfile.TemporaryDirectory() as directory:
    native = Path(directory) / 'unary-min-negation'
    subprocess.run([salus, 'build', '-o', native, *flags, source], check=True)
    for engine, command in (
        ('MIR', [salus, 'run', '--engine', 'mir', *flags, source]),
        ('native', [native]),
    ):
        result = subprocess.run(command, capture_output=True, text=True)
        observed = (result.returncode, result.stdout, result.stderr.splitlines())
        assert observed == (1, '', expected), (engine, observed)
        print(f'{engine}: 11:18 unary overflow and ordered unwind match')
PY
```

Verified on both engines using the toolchain at `3af9f8e` on macOS arm64 with a standard build and Apple Clang 21.0.0. The SHA-256 of the source file is `5459399a9dfbc1fbcf331c32c4dd45edbcc9c9f57d9fa9b62e165cbc5e966869`. This observation covers only this single run of a standard build with tracing enabled.
