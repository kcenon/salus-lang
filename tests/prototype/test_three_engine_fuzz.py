"""Track L6 tests: seeded 3-engine differential fuzzing across AST, MIR, and Native LLVM."""
import random
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


def generate_case(seed: int) -> tuple[str, int]:
    rng = random.Random(seed)
    a = rng.randint(1, 30)
    b = rng.randint(1, 30)
    c = rng.randint(1, 20)
    thresh = rng.randint(5, 25)
    mult = rng.randint(2, 5)
    use_some = rng.choice([True, False])
    use_ok = rng.choice([True, False])
    branch_op = rng.choice(["+", "-", "*"])
    loop_bound = rng.randint(2, 6)

    opt_init = f"Some({a})" if use_some else "None"
    res_init = f"Ok({b})" if use_ok else f"Err(FuzzErr {{ code: {c} }})"

    source = (
        f"module demo.fuzz_{seed};\n"
        "struct FuzzErr { code: i32; }\n"
        "struct Boxed<T> {\n"
        "    val: T;\n"
        "    ~Boxed() { trace::audit(\"drop-box\"); }\n"
        "}\n"
        "struct Counter { n: i32; }\n"
        "fn bump(x: &mut Counter, d: i32) { x.n = x.n + d; }\n"
        "fn pick_ref(x: &Counter, y: &Counter) -> &Counter {\n"
        "    if x.n >= y.n { return x; }\n"
        "    y\n"
        "}\n"
        "fn main() {\n"
        f"    var c1 = Counter {{ n: {a} }};\n"
        f"    var c2 = Counter {{ n: {b} }};\n"
        f"    let r = pick_ref(&c1, &c2);\n"
        f"    let snap = r.n;\n"
        f"    bump(&mut c1, {c});\n"
        f"    var acc: i32 = snap {branch_op} c1.n;\n"
        f"    var i: i32 = 0;\n"
        f"    while i < {loop_bound} {{\n"
        f"        if i % 2 == 0 {{ acc = acc + i; }} else {{ acc = acc - 1; }}\n"
        f"        i = i + 1;\n"
        f"    }}\n"
        f"    var vec: Vec<i32> = Vec::<i32>::new();\n"
        f"    vec.push({a});\n"
        f"    vec.push({b});\n"
        f"    vec.push({c});\n"
        f"    vec.push({a + b});\n"
        f"    let mapped = vec.filter(|x| x >= {thresh}).map(|x| x * {mult});\n"
        f"    var vsum: i32 = 0;\n"
        f"    for v in &mapped {{ vsum = vsum + v; }}\n"
        f"    let opt: i32? = {opt_init};\n"
        f"    let oval = opt.map(|x| x + {mult}) ?? {c};\n"
        f"    let res: Result<i32, FuzzErr> = {res_init};\n"
        f"    let res2 = res.map(|x| x * 2);\n"
        f"    let rval = match res2 {{\n"
        f"        Ok(v) => v,\n"
        f"        Err(e) => e.code,\n"
        f"    }};\n"
        f"    let phi = Phi::new(acc + vsum + oval + rval);\n"
        f"    let phi2 = phi.map(|x| x + 1);\n"
        f"    let boxed = Boxed::<i32> {{ val: phi2.reveal(\"fuzz-out\") }};\n"
        f"    io::println(boxed.val);\n"
        "}\n"
    )
    # Compare every engine with a Python oracle. Identical empty or incorrect
    # output from all three engines must fail the test.
    snap, bumped = max(a, b), a + c
    acc = {"+": snap + bumped, "-": snap - bumped, "*": snap * bumped}[branch_op]
    acc += sum(i if i % 2 == 0 else -1 for i in range(loop_bound))
    vsum = mult * sum(x for x in (a, b, c, a + b) if x >= thresh)
    oval = a + mult if use_some else c
    rval = 2 * b if use_ok else c
    return source, acc + vsum + oval + rval + 1


class ThreeEngineDifferentialFuzzTests(unittest.TestCase):
    def test_seeded_differential_parity_ast_mir_native(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for seed in range(1, 21):
                with self.subTest(seed=seed):
                    src = tmp / f"fuzz_{seed}.sal"
                    source, value = generate_case(seed)
                    src.write_text(source, encoding="utf-8")
                    expected = (f"{value}\n", "audit:fuzz-out\naudit:drop-box\n")
                    for engine in ENGINES:
                        res = subprocess.run(
                            [str(SALUS), "run", "--engine", engine, str(src)],
                            capture_output=True,
                            text=True,
                            timeout=60,
                        )
                        self.assertEqual(res.returncode, 0, f"seed={seed} {engine}: {res.stderr}")
                        self.assertEqual((res.stdout, res.stderr), expected, f"seed={seed} {engine}")


if __name__ == "__main__":
    unittest.main()
