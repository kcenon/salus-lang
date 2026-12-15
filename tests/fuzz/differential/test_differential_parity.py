"""Differential parity tests across C99 framing, AST vs MIR, and MIR vs LLVM native (C-6)."""

from __future__ import annotations

import os
import random
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))


class DifferentialParityTests(unittest.TestCase):
    def test_c99_framing_differential_1000_inputs(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            driver = Path(tmp) / "driver.cc"
            driver.write_text(
                """
                #include <cstdint>
                #include <cstddef>
                #include <vector>
                extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);
                int main() {
                    uint64_t state = 0x9e3779b97f4a7c15ULL;
                    for (int i = 0; i < 1000; ++i) {
                        size_t len = (i % 64) + 2;
                        std::vector<uint8_t> buf(len);
                        for (size_t j = 0; j < len; ++j) {
                            state ^= state >> 12;
                            state ^= state << 25;
                            state ^= state >> 27;
                            buf[j] = static_cast<uint8_t>((state * 0x2545F4914F6CDD1DULL) >> 56);
                        }
                        LLVMFuzzerTestOneInput(buf.data(), buf.size());
                    }
                    return 0;
                }
                """,
                encoding="utf-8",
            )
            shim_obj = Path(tmp) / "framing_shim.o"
            bin_path = Path(tmp) / "c99_diff"
            subprocess.run(
                ["cc", "-std=c99", "-O1", "-I", str(ROOT / "runtime/abi"), "-c",
                 str(ROOT / "stdlib/salus/framing_shim.c"), "-o", str(shim_obj)],
                check=True,
            )
            subprocess.run(
                ["c++", "-std=c++20", "-O1", "-I", str(ROOT / "runtime/abi"),
                 str(ROOT / "tests/fuzz/differential/c99_vs_sal_framing_fuzz.cc"),
                 str(driver), str(shim_obj), "-lpthread", "-o", str(bin_path)],
                check=True,
            )
            res = subprocess.run([str(bin_path)], capture_output=True, text=True)
            self.assertEqual(res.returncode, 0, res.stderr)

    def test_ast_vs_mir_vs_llvm_differential_parity(self) -> None:
        if "SALUS_BIN" in os.environ:
            self.assertTrue(SALUS.is_file() and os.access(SALUS, os.X_OK), f"invalid SALUS_BIN: {SALUS}")
        elif not SALUS.is_file():
            self.skipTest(f"salus binary not built at {SALUS}")
        rng = random.Random(20261213)
        with tempfile.TemporaryDirectory() as tmp:
            for idx in range(12):
                a = rng.randint(-50, 50)
                b = rng.randint(1, 25)
                n = rng.randint(1, 15)
                sel = rng.randint(0, 2)
                offset = n // 2
                acc = a + sum(b - x if x < 0 else (3 * x) // b for x in range(-offset, n - offset))
                expected = (f"{(acc + 1, acc - 1, acc * 2)[sel]}\n", "")
                src = (
                    f"module diff_p_{idx};\n"
                    "fn step(x: i32, y: i32) -> i32 {\n"
                    "    if x < 0 { -x + y } else { (x * 3) / y }\n"
                    "}\n"
                    "fn main() {\n"
                    f"    var acc: i32 = {a};\n"
                    f"    for i in 0..{n} {{\n"
                    f"        acc = acc + step(i - {offset}, {b});\n"
                    "    }\n"
                    f"    let out: i32 = match {sel} {{\n"
                    "        0 => acc + 1,\n"
                    "        1 => acc - 1,\n"
                    "        _ => acc * 2,\n"
                    "    };\n"
                    "    io::println(out);\n"
                    "}\n"
                )
                sal_file = Path(tmp) / f"case_{idx}.sal"
                sal_file.write_text(src, encoding="utf-8")
                ast = subprocess.run(
                    [str(SALUS), "run", "--engine", "ast", str(sal_file)],
                    capture_output=True, text=True, check=True,
                )
                mir = subprocess.run(
                    [str(SALUS), "run", "--engine", "mir", str(sal_file)],
                    capture_output=True, text=True, check=True,
                )
                self.assertEqual((ast.stdout, ast.stderr), expected, f"case {idx} AST")
                self.assertEqual((mir.stdout, mir.stderr), expected, f"case {idx} MIR")
                if idx < 4:
                    native_bin = Path(tmp) / f"case_{idx}.bin"
                    subprocess.run(
                        [str(SALUS), "build", "-o", str(native_bin), str(sal_file)],
                        capture_output=True, text=True, check=True,
                    )
                    nat = subprocess.run([str(native_bin)], capture_output=True, text=True, check=True)
                    self.assertEqual((nat.stdout, nat.stderr), expected, f"case {idx} native")


if __name__ == "__main__":
    unittest.main()
