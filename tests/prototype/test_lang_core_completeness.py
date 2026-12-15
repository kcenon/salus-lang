"""Track S5 tests (LC-2 & LC-3): dedicated cross-module generics and documented language features across 3 engines."""
from __future__ import annotations

import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
ENGINES = ("ast", "mir", "native")


class LangCoreCompletenessTests(unittest.TestCase):
    def assert_three_engines(self, entry: Path, expected_out: str) -> None:
        for engine in ENGINES:
            with self.subTest(engine=engine):
                res = subprocess.run(
                    [str(SALUS), "run", "--engine", engine, str(entry)],
                    cwd=entry.parent,
                    capture_output=True,
                    text=True,
                    timeout=60,
                )
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                self.assertEqual(res.stdout, expected_out)

    def test_cross_module_generic_instantiation_three_engines(self) -> None:
        """LC-2: Module A exports generic struct/fn; Module B exports concrete struct; main instantiates A<B>."""
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            (d / "mod_a.sal").write_text(
                "module mod_a;\n"
                "export struct Pair<T, U> {\n"
                "    export first: T;\n"
                "    export second: U;\n"
                "}\n"
                "export fn make_pair<T, U>(a: T, b: U) -> Pair<T, U> {\n"
                "    Pair::<T, U> { first: a, second: b }\n"
                "}\n",
                encoding="utf-8",
            )
            (d / "mod_b.sal").write_text(
                "module mod_b;\n"
                "export struct Reading {\n"
                "    export bpm: i32;\n"
                "}\n",
                encoding="utf-8",
            )
            main = d / "main.sal"
            main.write_text(
                "module app;\n"
                "import mod_a;\n"
                "import mod_b;\n"
                "fn main() {\n"
                "    let p = mod_a::make_pair::<mod_b::Reading, str>(mod_b::Reading { bpm: 74 }, \"normal\");\n"
                "    io::println(p.first.bpm);\n"
                "    io::println(p.second);\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(main, "74\nnormal\n")

    def test_documented_syntax_features_three_engines(self) -> None:
        """LC-3: while let, if let, tuple patterns, pipe operator |>, default/named params, loop break value."""
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / "features.sal"
            src.write_text(
                "module demo.features;\n"
                "fn add_scaled(x: i32, factor: i32 = 2, offset: i32 = 1) -> i32 {\n"
                "    x * factor + offset\n"
                "}\n"
                "fn double(x: i32) -> i32 { x * 2 }\n"
                "fn divmod(a: i32, b: i32) -> (i32, i32) { (a / b, a % b) }\n"
                "fn main() {\n"
                "    // Default & named parameters\n"
                "    io::println(add_scaled(5));\n"
                "    io::println(add_scaled(5, offset: 10));\n"
                "    // Pipe operator |>\n"
                "    let piped = 3 |> double() |> add_scaled(factor: 3, offset: 2);\n"
                "    io::println(piped);\n"
                "    // Tuple destructuring\n"
                "    let (q, r) = divmod(17, 5);\n"
                "    io::println(q);\n"
                "    io::println(r);\n"
                "    // if let\n"
                "    let maybe: i32? = Some(42);\n"
                "    if let Some(v) = maybe {\n"
                "        io::println(v);\n"
                "    }\n"
                "    // while let with Vec::pop\n"
                "    var stack: Vec<i32> = Vec::<i32>::new();\n"
                "    stack.push(1);\n"
                "    stack.push(2);\n"
                "    stack.push(3);\n"
                "    var total: i32 = 0;\n"
                "    while let Some(top) = stack.pop() {\n"
                "        total += top;\n"
                "    }\n"
                "    io::println(total);\n"
                "    // loop with break value\n"
                "    var k: i32 = 0;\n"
                "    let found: i32 = loop {\n"
                "        k += 1;\n"
                "        if k * k > 20 {\n"
                "            break k;\n"
                "        }\n"
                "    };\n"
                "    io::println(found);\n"
                "}\n",
                encoding="utf-8",
            )
            self.assert_three_engines(src, "11\n20\n20\n3\n2\n42\n6\n5\n")


if __name__ == "__main__":
    unittest.main()
