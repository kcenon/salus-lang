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

                    rel_bin = Path(tmp) / f"case_{idx}.release.bin"
                    subprocess.run(
                        [str(SALUS), "build", "--release", "-o", str(rel_bin), str(sal_file)],
                        capture_output=True, text=True, check=True,
                    )
                    rel = subprocess.run([str(rel_bin)], capture_output=True, text=True, check=True)
                    self.assertEqual((rel.stdout, rel.stderr), expected, f"case {idx} release")

    def test_cpp_differential_and_sal_fuzzers_compile_and_run(self) -> None:
        if "SALUS_BIN" in os.environ:
            self.assertTrue(SALUS.is_file() and os.access(SALUS, os.X_OK), f"invalid SALUS_BIN: {SALUS}")
        elif not SALUS.is_file():
            self.skipTest(f"salus binary not built at {SALUS}")

        build_dir = SALUS.parent
        static_lib = build_dir / "libsalus_compiler_lib.a"
        if static_lib.is_file():
            link_inputs = [str(static_lib)]
        else:
            objs = [
                str(p) for p in sorted(build_dir.glob("*.o"))
                if p.name != "main.o" and not p.name.startswith(("rt-", "san-rt-"))
            ]
            if not objs:
                self.skipTest(f"no compiler archive or object files under {build_dir}")
            link_inputs = objs

        cxx = os.environ.get("SALUS_CLANGXX") or os.environ.get("CXX") or "c++"
        targets = (
            ("diff_ast_mir", ROOT / "tests/fuzz/differential/ast_vs_mir_fuzz.cc", ROOT / "tests/fuzz/corpus/diff_ast_mir"),
            ("diff_mir_llvm", ROOT / "tests/fuzz/differential/mir_vs_llvm_fuzz.cc", ROOT / "tests/fuzz/corpus/diff_mir_llvm"),
            ("sal_framing", ROOT / "tests/fuzz/sal/framing_fuzz.cc", ROOT / "tests/fuzz/corpus/sal_framing"),
            ("sal_http", ROOT / "tests/fuzz/sal/http_fuzz.cc", ROOT / "tests/fuzz/corpus/sal_http"),
            ("sal_json", ROOT / "tests/fuzz/sal/json_fuzz.cc", ROOT / "tests/fuzz/corpus/sal_json"),
            ("sal_hl7", ROOT / "tests/fuzz/sal/hl7_fuzz.cc", ROOT / "tests/fuzz/corpus/sal_hl7"),
            ("sal_fhir", ROOT / "tests/fuzz/sal/fhir_fuzz.cc", ROOT / "tests/fuzz/corpus/sal_fhir"),
        )

        driver_code = """\
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int main(int argc, char** argv) {
    if (argc >= 2 && std::filesystem::is_directory(argv[1])) {
        for (const auto& entry : std::filesystem::directory_iterator(argv[1])) {
            if (!entry.is_regular_file()) continue;
            std::ifstream in(entry.path(), std::ios::binary);
            std::vector<uint8_t> buf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            LLVMFuzzerTestOneInput(buf.data(), buf.size());
        }
    }
    const uint8_t empty[1] = {0};
    LLVMFuzzerTestOneInput(empty, 0);
    int random_iters = 64;
    if (argc >= 3) {
        random_iters = std::atoi(argv[2]);
        if (random_iters < 0) random_iters = 0;
    }
    uint64_t state = 0x9e3779b97f4a7c15ULL;
    for (int i = 0; i < random_iters; ++i) {
        size_t len = static_cast<size_t>((i % 48) + 8);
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
"""
        env = dict(os.environ, SALUS_STDLIB_DIR=str(ROOT / "stdlib"), SALUS_DRIVER_BIN=str(SALUS))
        with tempfile.TemporaryDirectory() as tmp:
            driver = Path(tmp) / "fuzz_smoke_driver.cc"
            driver.write_text(driver_code, encoding="utf-8")
            driver_obj = Path(tmp) / "fuzz_smoke_driver.o"
            subprocess.run(
                [cxx, "-std=c++20", "-O1", "-c", str(driver), "-o", str(driver_obj)],
                check=True, capture_output=True, text=True,
            )
            proto_inc = [
                arg
                for d in (
                    ROOT / "compiler/prototype",
                    *(ROOT / "compiler/prototype" / layer for layer in ("frontend", "typeck", "mir", "codegen", "runtime", "cli")),
                )
                for arg in ("-I", str(d))
            ]
            for name, src, corpus in targets:
                with self.subTest(fuzzer=name):
                    self.assertTrue(src.is_file(), f"missing fuzzer source: {src}")
                    bin_path = Path(tmp) / f"{name}_smoke"
                    comp = subprocess.run(
                        [cxx, "-std=c++20", "-O1", *proto_inc,
                         "-I", str(ROOT / "tests/fuzz/sal"), str(src), str(driver_obj),
                         *link_inputs, "-ldl", "-lpthread", "-o", str(bin_path)],
                        capture_output=True, text=True,
                    )
                    self.assertEqual(comp.returncode, 0, f"{name} compile failed:\n{comp.stderr}")
                    iters = "8" if name == "diff_mir_llvm" else "64"
                    run = subprocess.run(
                        [str(bin_path), str(corpus), iters],
                        cwd=ROOT, env=env, capture_output=True, text=True, timeout=120,
                    )
                    self.assertEqual(run.returncode, 0, f"{name} smoke run failed:\n{run.stderr}")


if __name__ == "__main__":
    unittest.main()
