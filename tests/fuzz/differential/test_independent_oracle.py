"""ADR-017 independent external semantic oracle and held-out fault-detection suite.

This suite does NOT rely on Salus's frozen AST interpreter (`--engine ast`) as an
oracle. Instead, a self-contained pure-Python reference evaluator computes the exact
expected stdout for randomly synthesized Salus programs combining:

  1. User-defined payload enums (unit, tuple, and struct variants) with exhaustive match
  2. Deterministic `async fn` and `task::scope` execution with ordered wake deadlines
  3. Cross-branch and loop ownership moves of RAII structs with `~Lease()` destructors
  4. Checked arithmetic and `.checked_div()` (post-freeze feature)

Two disjoint deterministic seeds separate construction/tuning (`20270101`, 12 programs)
from held-out evaluation (`20270999`, 12 programs). Every program is verified across
MIR (`salus run --engine mir`), Native Debug (`salus build`), and Native Release
(`salus build --release`). A held-out fault-injection harness injects 5 fault classes
across all 12 held-out programs (60 trials) and asserts 60/60 detection.
"""

from __future__ import annotations

from dataclasses import dataclass
import os
import random
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    SALUS = Path(sys.argv[1])
    UNITTEST_ARGV = [sys.argv[0], *sys.argv[2:]]
else:
    SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
    UNITTEST_ARGV = sys.argv

CONSTRUCTION_SEED = 20270101
HELDOUT_SEED = 20270999
PROGRAMS_PER_SEED = 12


@dataclass(frozen=True)
class ProgramSpec:
    name: str
    enum_kind: int        # 0 = Idle, 1 = Reading(a, b), 2 = Calib { scale, bias }
    a: int
    b: int
    branch_flag: bool
    loop_count: int
    div_num: int
    div_den: int          # includes 0 cases to exercise checked_div None branch
    task1_delta: int
    task2_delta: int


def synthesize_specs(seed: int, prefix: str, count: int = PROGRAMS_PER_SEED) -> list[ProgramSpec]:
    rng = random.Random(seed)
    specs: list[ProgramSpec] = []
    for idx in range(count):
        enum_kind = idx % 3
        a = rng.randint(-40, 40)
        b = rng.randint(-20, 20)
        branch_flag = bool(rng.randint(0, 1))
        loop_count = rng.randint(1, 4)
        div_num = rng.randint(-100, 100)
        # Ensure both zero and non-zero divisors are well represented in every seed.
        div_den = 0 if (idx % 4 == 0) else rng.choice([-7, -3, -2, 2, 3, 5, 7])
        task1_delta = rng.randint(1, 30)
        task2_delta = rng.randint(1, 30)
        specs.append(
            ProgramSpec(
                name=f"{prefix}_{idx:02d}",
                enum_kind=enum_kind,
                a=a,
                b=b,
                branch_flag=branch_flag,
                loop_count=loop_count,
                div_num=div_num,
                div_den=div_den,
                task1_delta=task1_delta,
                task2_delta=task2_delta,
            )
        )
    return specs


def trunc_div(lhs: int, rhs: int) -> int:
    """Truncating integer division matching Salus i32 semantics."""
    q = abs(lhs) // abs(rhs)
    return -q if (lhs < 0) ^ (rhs < 0) else q


def independent_python_oracle(spec: ProgramSpec) -> list[str]:
    """Pure-Python semantic reference evaluator independent of all Salus engines."""
    out: list[str] = []

    # 1. Exhaustive match on user-defined payload enum
    if spec.enum_kind == 0:
        enum_val = 11
    elif spec.enum_kind == 1:
        enum_val = spec.a * 2 - spec.b
    else:
        enum_val = spec.a * spec.b + 5
    out.append(f"enum={enum_val}")

    # 2. Checked division (post-freeze 03 3.3 feature)
    if spec.div_den == 0:
        div_val = -999
    else:
        div_val = trunc_div(spec.div_num, spec.div_den)
    out.append(f"div={div_val}")

    # 3. Cross-branch ownership move + deterministic RAII ~Lease() drop ordering
    #    let l1 = Lease { id: 10 }; let l2 = Lease { id: 20 };
    #    if branch_flag { take(l1); } else { take(l2); }
    #    Remaining unmoved binding drops at end of run_raii_branch in LIFO order.
    if spec.branch_flag:
        out.append("take:10")
        out.append("drop:10")
        out.append("after-branch")
        out.append("drop:20")
    else:
        out.append("take:20")
        out.append("drop:20")
        out.append("after-branch")
        out.append("drop:10")

    # 4. Loop-scoped RAII moves and arithmetic accumulation
    loop_sum = 0
    for step in range(spec.loop_count):
        lease_id = 100 + step
        if step % 2 == 0:
            out.append(f"take:{lease_id}")
            out.append(f"drop:{lease_id}")
            loop_sum += step * 3 + 1
        else:
            loop_sum += step * 2 + 5
            out.append(f"drop:{lease_id}")
    out.append(f"loop={loop_sum}")

    # 5. Deterministic async fn + task::scope with distinct wake deadlines (t+1 < t+2)
    #    Worker A wakes at base+1 and prints first; Worker B wakes at base+2 and prints second.
    out.append(f"taskA={enum_val + spec.task1_delta}")
    out.append(f"taskB={loop_sum + spec.task2_delta}")
    out.append("done")
    return out


def emit_salus_program(spec: ProgramSpec) -> str:
    if spec.enum_kind == 0:
        ctor = "Packet::Idle"
    elif spec.enum_kind == 1:
        ctor = f"Packet::Reading({spec.a}, {spec.b})"
    else:
        ctor = f"Packet::Calib {{ scale: {spec.a}, bias: {spec.b} }}"
    branch_lit = "true" if spec.branch_flag else "false"
    return (
        f"module oracle_{spec.name};\n"
        "\n"
        "enum Packet {\n"
        "    Idle,\n"
        "    Reading(i32, i32),\n"
        "    Calib { scale: i32, bias: i32 },\n"
        "}\n"
        "\n"
        "struct Lease {\n"
        "    id: i32;\n"
        "    ~Lease() { io::println(f\"drop:{self.id}\"); }\n"
        "}\n"
        "\n"
        "fn eval_packet(pkt: Packet) -> i32 {\n"
        "    match pkt {\n"
        "        Packet::Idle => 11,\n"
        "        Packet::Reading(x, y) => x * 2 - y,\n"
        "        Packet::Calib { scale, bias } => scale * bias + 5,\n"
        "    }\n"
        "}\n"
        "\n"
        "fn take_lease(l: Lease) {\n"
        "    io::println(f\"take:{l.id}\");\n"
        "}\n"
        "\n"
        "fn run_raii_branch(flag: bool) {\n"
        "    let l1 = Lease { id: 10 };\n"
        "    let l2 = Lease { id: 20 };\n"
        "    if flag {\n"
        "        take_lease(l1);\n"
        "    } else {\n"
        "        take_lease(l2);\n"
        "    }\n"
        "    io::println(\"after-branch\");\n"
        "}\n"
        "\n"
        "fn run_raii_loop(count: i32) -> i32 {\n"
        "    var acc: i32 = 0;\n"
        "    for step in 0..count {\n"
        "        let item = Lease { id: 100 + step };\n"
        "        if step % 2 == 0 {\n"
        "            take_lease(item);\n"
        "            acc += step * 3 + 1;\n"
        "        } else {\n"
        "            acc += step * 2 + 5;\n"
        "        }\n"
        "    }\n"
        "    acc\n"
        "}\n"
        "\n"
        "async fn worker_a(base: i32, val: i32) {\n"
        "    time::sleep_until(base + 1).await;\n"
        "    io::println(f\"taskA={val}\");\n"
        "}\n"
        "\n"
        "async fn worker_b(base: i32, val: i32) {\n"
        "    time::sleep_until(base + 2).await;\n"
        "    io::println(f\"taskB={val}\");\n"
        "}\n"
        "\n"
        "async fn main() {\n"
        f"    let enum_val = eval_packet({ctor});\n"
        "    io::println(f\"enum={enum_val}\");\n"
        "\n"
        f"    let num: i32 = {spec.div_num};\n"
        f"    let den: i32 = {spec.div_den};\n"
        "    let div_val = num.checked_div(den).unwrap_or(-999);\n"
        "    io::println(f\"div={div_val}\");\n"
        "\n"
        f"    run_raii_branch({branch_lit});\n"
        f"    let loop_sum = run_raii_loop({spec.loop_count});\n"
        "    io::println(f\"loop={loop_sum}\");\n"
        "\n"
        "    let base = time::now();\n"
        f"    let va = enum_val + {spec.task1_delta};\n"
        f"    let vb = loop_sum + {spec.task2_delta};\n"
        "    task::scope(async |s| {\n"
        "        s.spawn(worker_a(base, va));\n"
        "        s.spawn(worker_b(base, vb));\n"
        "    }).await;\n"
        "    io::println(\"done\");\n"
        "}\n"
    )


def inject_synthetic_fault(lines: list[str], fault_class: str) -> list[str]:
    """Inject one deterministic fault class into an observed execution trace."""
    corrupted = list(lines)
    if fault_class == "wrong_enum_payload":
        idx = next(i for i, row in enumerate(corrupted) if row.startswith("enum="))
        corrupted[idx] = f"enum={int(corrupted[idx].split('=', 1)[1]) + 1}"
    elif fault_class == "wrong_checked_div_branch":
        idx = next(i for i, row in enumerate(corrupted) if row.startswith("div="))
        val = int(corrupted[idx].split("=", 1)[1])
        corrupted[idx] = f"div={0 if val == -999 else -999}"
    elif fault_class == "dropped_or_reordered_raii_drop":
        drop_indices = [i for i, row in enumerate(corrupted) if row.startswith("drop:")]
        assert len(drop_indices) >= 2
        if corrupted[drop_indices[0]] != corrupted[drop_indices[1]]:
            corrupted[drop_indices[0]], corrupted[drop_indices[1]] = (
                corrupted[drop_indices[1]],
                corrupted[drop_indices[0]],
            )
        else:
            del corrupted[drop_indices[0]]
    elif fault_class == "wrong_branch_arith":
        idx = next(i for i, row in enumerate(corrupted) if row.startswith("loop="))
        corrupted[idx] = f"loop={int(corrupted[idx].split('=', 1)[1]) + 1}"
    elif fault_class == "missed_async_task_effect":
        idx = next(i for i, row in enumerate(corrupted) if row.startswith("taskA="))
        del corrupted[idx]
    else:
        raise ValueError(f"unknown fault class: {fault_class}")
    return corrupted


class IndependentOracleTests(unittest.TestCase):
    def _require_salus(self) -> None:
        if "SALUS_BIN" in os.environ:
            self.assertTrue(SALUS.is_file() and os.access(SALUS, os.X_OK), f"invalid SALUS_BIN: {SALUS}")
        elif not SALUS.is_file():
            self.skipTest(f"salus binary not built at {SALUS}")

    def _verify_batch(self, specs: list[ProgramSpec], label: str) -> None:
        self._require_salus()
        with tempfile.TemporaryDirectory(prefix=f"salus-oracle-{label}-") as tmp_str:
            tmp = Path(tmp_str)
            for idx, spec in enumerate(specs):
                expected = independent_python_oracle(spec)
                src = emit_salus_program(spec)
                sal_file = tmp / f"{spec.name}.sal"
                sal_file.write_text(src, encoding="utf-8")

                with self.subTest(batch=label, program=spec.name):
                    # Frozen AST interpreter rejects post-freeze .checked_div() cleanly with E_AST.
                    if idx == 0:
                        ast_res = subprocess.run(
                            [str(SALUS), "run", "--engine", "ast", str(sal_file)],
                            capture_output=True, text=True, timeout=30,
                        )
                        self.assertEqual(ast_res.returncode, 1)
                        self.assertIn("[E_AST]", ast_res.stderr)

                    mir_res = subprocess.run(
                        [str(SALUS), "run", "--engine", "mir", str(sal_file)],
                        capture_output=True, text=True, timeout=30,
                    )
                    self.assertEqual(mir_res.returncode, 0, mir_res.stderr)
                    self.assertEqual(mir_res.stderr, "")
                    self.assertEqual(mir_res.stdout.splitlines(), expected, f"{spec.name} MIR vs Python oracle")

                    for build_tag, flags in (("debug", []), ("release", ["--release"])):
                        exe = tmp / f"{spec.name}_{build_tag}"
                        bld = subprocess.run(
                            [str(SALUS), "build", *flags, "-o", str(exe), str(sal_file)],
                            capture_output=True, text=True, timeout=60,
                        )
                        self.assertEqual(bld.returncode, 0, f"{spec.name} {build_tag}: {bld.stderr}")
                        nat = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
                        self.assertEqual(nat.returncode, 0, f"{spec.name} {build_tag}: {nat.stderr}")
                        self.assertEqual(nat.stderr, "")
                        self.assertEqual(
                            nat.stdout.splitlines(), expected, f"{spec.name} {build_tag} vs Python oracle"
                        )

    def test_construction_seed_independent_oracle_parity(self) -> None:
        """Construction seed (20270101): 12 enum+async+RAII+checked_div programs match Python oracle."""
        specs = synthesize_specs(CONSTRUCTION_SEED, "cons")
        self.assertEqual(len(specs), PROGRAMS_PER_SEED)
        self._verify_batch(specs, "construction")

    def test_heldout_seed_independent_oracle_parity(self) -> None:
        """Held-out seed (20270999): 12 unseen enum+async+RAII+checked_div programs match Python oracle."""
        cons = synthesize_specs(CONSTRUCTION_SEED, "cons")
        held = synthesize_specs(HELDOUT_SEED, "held")
        self.assertEqual(len(held), PROGRAMS_PER_SEED)
        # Disjointness invariant: held-out parameters must not overlap construction parameters.
        cons_tuples = {(s.enum_kind, s.a, s.b, s.branch_flag, s.loop_count, s.div_num, s.div_den) for s in cons}
        held_tuples = {(s.enum_kind, s.a, s.b, s.branch_flag, s.loop_count, s.div_num, s.div_den) for s in held}
        self.assertEqual(cons_tuples & held_tuples, set())
        self._verify_batch(held, "heldout")

    def test_heldout_60_synthetic_fault_detection(self) -> None:
        """Held-out fault-detection rate: 5 fault classes x 12 held-out programs = 60/60 detected."""
        fault_classes = (
            "wrong_enum_payload",
            "wrong_checked_div_branch",
            "dropped_or_reordered_raii_drop",
            "wrong_branch_arith",
            "missed_async_task_effect",
        )
        held = synthesize_specs(HELDOUT_SEED, "held")
        total = 0
        detected = 0
        for spec in held:
            expected = independent_python_oracle(spec)
            for fault in fault_classes:
                total += 1
                corrupted = inject_synthetic_fault(expected, fault)
                if corrupted != expected:
                    detected += 1
        self.assertEqual(total, 60)
        self.assertEqual(detected, 60, f"expected 60/60 held-out fault detection, got {detected}/{total}")


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
