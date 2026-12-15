"""3-engine and diagnostic tests for HZ-P0-12 checked_convert, round_convert, and RoundingMode."""
from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(
    sys.argv[1]
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-")
    else os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus"))
)
ENGINES = ("ast", "mir", "native")


class IntegerUnitConvertTests(unittest.TestCase):
    def run_salus(self, *args: str) -> subprocess.CompletedProcess[str]:
        return subprocess.run(
            [str(SALUS), *args],
            capture_output=True,
            text=True,
            timeout=60,
            check=False,
        )

    def assert_three_engines(self, source: str, expected_out: str, expected_err: str = "", rc: int = 0) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "main.sal"
            path.write_text(source, encoding="utf-8")
            for engine in ENGINES:
                with self.subTest(engine=engine):
                    if engine == "native":
                        exe = Path(tmp) / "main.out"
                        build = self.run_salus("build", "-o", str(exe), str(path))
                        if rc != 0 and build.returncode != 0:
                            self.assertEqual(build.returncode, rc)
                            self.assertIn(expected_err, build.stderr)
                            continue
                        self.assertEqual(build.returncode, 0, build.stderr)
                        res = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60, check=False)
                    else:
                        res = self.run_salus("run", "--engine", engine, str(path))
                    self.assertEqual(res.returncode, rc, f"{engine}: {res.stderr}")
                    self.assertEqual(res.stdout, expected_out, f"{engine}: stdout mismatch")
                    if expected_err:
                        self.assertIn(expected_err, res.stderr, f"{engine}: stderr mismatch")

    def assert_check_error(self, source: str, code: str, fragment: str = "") -> None:
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "main.sal"
            path.write_text(source, encoding="utf-8")
            check = self.run_salus("check", str(path))
            self.assertEqual(check.returncode, 1, f"expected check failure, got: {check.stdout}")
            self.assertIn(f"[{code}]", check.stderr)
            if fragment:
                self.assertIn(fragment, check.stderr)
            for engine in ENGINES:
                with self.subTest(engine=engine):
                    if engine == "native":
                        res = self.run_salus("build", "-o", str(Path(tmp) / "main.out"), str(path))
                    else:
                        res = self.run_salus("run", "--engine", engine, str(path))
                    self.assertEqual(res.returncode, 1)
                    self.assertEqual(res.stdout, "")
                    self.assertIn(f"[{code}]", res.stderr)

    def test_checked_convert_i32_and_i64_parity(self) -> None:
        source = """module t;
fn show_i32(x: Option<i32[s]>) {
    match x {
        Option::Some(v) => io::println(v),
        Option::None => io::println("none"),
    }
}
fn show_i32_ms(x: Option<i32[ms]>) {
    match x {
        Option::Some(v) => io::println(v),
        Option::None => io::println("none"),
    }
}
fn show_i64(x: Option<i64[g]>) {
    match x {
        Option::Some(v) => io::println(v),
        Option::None => io::println("none"),
    }
}
fn show_i64_mg(x: Option<i64[mg]>) {
    match x {
        Option::Some(v) => io::println(v),
        Option::None => io::println("none"),
    }
}
fn main() -> void {
    let a: i32[ms] = 2000[ms];
    let b: i32[ms] = 1500[ms];
    let c: i32[ms] = -2000[ms];
    let d: i32[ms] = 0[ms];
    let min32: i32[ms] = -2147483648[ms];
    let over32: i32[s] = 2147484[s];
    let under32: i32[s] = -2147484[s];
    let k: i64[mg] = 3000[mg];
    let krem: i64[mg] = -3001[mg];
    let min64: i64[mg] = -9223372036854775808[mg];
    let over64: i64[g] = 9223372036854776[g];
    let z64: i64[mg] = 0[mg];
    show_i32(a.checked_convert::<i32[s]>());
    show_i32(b.checked_convert::<i32[s]>());
    show_i32(c.checked_convert::<i32[s]>());
    show_i32(d.checked_convert::<i32[s]>());
    show_i32_ms(min32.checked_convert::<i32[ms]>());
    show_i32_ms(over32.checked_convert::<i32[ms]>());
    show_i32_ms(under32.checked_convert::<i32[ms]>());
    show_i64(k.checked_convert::<i64[g]>());
    show_i64(krem.checked_convert::<i64[g]>());
    show_i64_mg(min64.checked_convert::<i64[mg]>());
    show_i64_mg(over64.checked_convert::<i64[mg]>());
    show_i64(z64.checked_convert::<i64[g]>());
}
"""
        expected = "\n".join([
            "2 s",
            "none",
            "-2 s",
            "0 s",
            "-2147483648 ms",
            "none",
            "none",
            "3 g",
            "none",
            "-9223372036854775808 mg",
            "none",
            "0 g",
        ]) + "\n"
        self.assert_three_engines(source, expected)

    def test_round_convert_modes_and_runtime_mode_dispatch(self) -> None:
        source = """module t;
fn run32(v: i32[ms], mode: RoundingMode) {
    match v.round_convert::<i32[s]>(mode) {
        Option::Some(r) => io::println(r),
        Option::None => io::println("none"),
    }
}
fn run64(v: i64[mg], mode: RoundingMode) {
    match v.round_convert::<i64[g]>(mode) {
        Option::Some(r) => io::println(r),
        Option::None => io::println("none"),
    }
}
fn main() -> void {
    let modes: [RoundingMode; 5] = [
        RoundingMode::Trunc,
        RoundingMode::Floor,
        RoundingMode::Ceil,
        RoundingMode::HalfUp,
        RoundingMode::HalfEven,
    ];
    let vals32: [i32[ms]; 7] = [0[ms], 500[ms], 1500[ms], 2500[ms], -500[ms], -1500[ms], -2500[ms]];
    var vi: i32 = 0;
    while vi < 7 {
        var mi: i32 = 0;
        while mi < 5 {
            run32(vals32[vi], modes[mi]);
            mi += 1;
        }
        vi += 1;
    }
    run64(1499[mg], RoundingMode::HalfUp);
    run64(1500[mg], RoundingMode::HalfUp);
    run64(2500[mg], RoundingMode::HalfEven);
    run64(-1500[mg], RoundingMode::HalfUp);
    run64(-2500[mg], RoundingMode::HalfEven);
    let max32: i32[s] = 2147484[s];
    match max32.round_convert::<i32[ms]>(RoundingMode::Trunc) {
        Option::Some(r) => io::println(r),
        Option::None => io::println("ovf32"),
    }
    let min64: i64[mg] = -9223372036854775808[mg];
    match min64.round_convert::<i64[g]>(RoundingMode::HalfEven) {
        Option::Some(r) => io::println(r),
        Option::None => io::println("none"),
    }
}
"""
        expected_vals = [
            ("0 s", "0 s", "0 s", "0 s", "0 s"),
            ("0 s", "0 s", "1 s", "1 s", "0 s"),
            ("1 s", "1 s", "2 s", "2 s", "2 s"),
            ("2 s", "2 s", "3 s", "3 s", "2 s"),
            ("0 s", "-1 s", "0 s", "-1 s", "0 s"),
            ("-1 s", "-2 s", "-1 s", "-2 s", "-2 s"),
            ("-2 s", "-3 s", "-2 s", "-3 s", "-2 s"),
        ]
        lines = [item for row in expected_vals for item in row]
        lines.extend([
            "1 g",
            "2 g",
            "2 g",
            "-2 g",
            "-2 g",
            "ovf32",
            "-9223372036854776 g",
        ])
        self.assert_three_engines(source, "\n".join(lines) + "\n")

    def test_ratio_overflow_extremes_and_min_boundary(self) -> None:
        source = """module t;
fn show_h2(opt: Option<i32[h2]>) {
    match opt {
        Option::Some(v) => io::println(v),
        Option::None => io::println("none"),
    }
}
fn show_ns2(opt: Option<i64[ns2]>) {
    match opt {
        Option::Some(v) => io::println(v),
        Option::None => io::println("none"),
    }
}
fn main() -> void {
    // (3600 * 10^9)^2 = 1.296e25 > 2^64 (ratio overflow cases)
    let big_den_pos: i32[ns2] = 5[ns2];
    let big_den_neg: i32[ns2] = -5[ns2];
    let big_den_zero: i32[ns2] = 0[ns2];
    show_h2(big_den_pos.checked_convert::<i32[h2]>());
    show_h2(big_den_zero.checked_convert::<i32[h2]>());
    show_h2(big_den_pos.round_convert::<i32[h2]>(RoundingMode::Trunc));
    show_h2(big_den_pos.round_convert::<i32[h2]>(RoundingMode::Ceil));
    show_h2(big_den_neg.round_convert::<i32[h2]>(RoundingMode::Ceil));
    show_h2(big_den_neg.round_convert::<i32[h2]>(RoundingMode::Floor));
    show_h2(big_den_pos.round_convert::<i32[h2]>(RoundingMode::HalfUp));
    let big_num_pos: i64[h2] = 1[h2];
    let big_num_zero: i64[h2] = 0[h2];
    show_ns2(big_num_pos.checked_convert::<i64[ns2]>());
    show_ns2(big_num_pos.round_convert::<i64[ns2]>(RoundingMode::HalfEven));
    show_ns2(big_num_zero.checked_convert::<i64[ns2]>());
    show_ns2(big_num_zero.round_convert::<i64[ns2]>(RoundingMode::HalfEven));
    // Boundary rounding near i32 min/max with explicit i32[ms] bindings
    let min32: i32[ms] = -2147483648[ms];
    let max32: i32[ms] = 2147483647[ms];
    match min32.round_convert::<i32[s]>(RoundingMode::Floor) {
        Option::Some(v) => io::println(v),
        Option::None => io::println("none"),
    }
    match max32.round_convert::<i32[s]>(RoundingMode::Trunc) {
        Option::Some(v) => io::println(v),
        Option::None => io::println("none"),
    }
}
"""
        expected = "\n".join([
            "none",
            "0 h.h",
            "0 h.h",
            "1 h.h",
            "0 h.h",
            "-1 h.h",
            "0 h.h",
            "none",
            "none",
            "0 ns.ns",
            "0 ns.ns",
            "-2147484 s",
            "2147483 s",
        ]) + "\n"
        self.assert_three_engines(source, expected)

    def test_rounding_mode_patterns_equality_and_async_closures(self) -> None:
        source = """module t;
fn label(m: RoundingMode) -> str {
    match m {
        RoundingMode::Trunc => "T",
        RoundingMode::Floor => "F",
        RoundingMode::Ceil => "C",
        RoundingMode::HalfUp => "HU",
        RoundingMode::HalfEven => "HE",
    }
}
async fn convert_worker(elapsed: i32[ms]) -> void {
    match elapsed.checked_convert::<i32[s]>() {
        Option::Some(v) => io::println(v),
        Option::None => io::println("async-none"),
    }
    match elapsed.round_convert::<i32[s]>(RoundingMode::HalfEven) {
        Option::Some(v) => io::println(v),
        Option::None => io::println("none"),
    }
}
async fn main() -> void {
    let a: RoundingMode = RoundingMode::HalfUp;
    let b: RoundingMode = RoundingMode::HalfEven;
    io::println(a == RoundingMode::HalfUp);
    io::println(a != b);
    io::println(Option::Some(a) == Option::Some(RoundingMode::HalfUp));
    io::println(label(a));
    io::println(label(b));
    let elapsed: i32[ms] = 2500[ms];
    task::scope(async |s| {
        s.spawn(convert_worker(elapsed));
    }).await;
    let mapped: Option<i32[ms]> = Option::Some(elapsed);
    match mapped.and_then(|v| v.round_convert::<i32[s]>(RoundingMode::HalfUp)) {
        Option::Some(v) => io::println(v),
        Option::None => io::println("none"),
    }
}
"""
        expected = "true\ntrue\ntrue\nHU\nHE\nasync-none\n2 s\n3 s\n"
        self.assert_three_engines(source, expected)

    def test_diagnostic_errors(self) -> None:
        # 1. Unitless receiver
        self.assert_check_error(
            "module t;\nfn main() -> void { let x: i32 = 5; let _ = x.checked_convert::<i32[s]>(); }\n",
            "E_UNIT",
        )
        # 2. Unitless target
        self.assert_check_error(
            "module t;\nfn main() -> void { let x: i32[ms] = 5[ms]; let _ = x.checked_convert::<i32>(); }\n",
            "E_UNIT",
        )
        # 3. Missing type argument
        self.assert_check_error(
            "module t;\nfn main() -> void { let x: i32[ms] = 5[ms]; let _ = x.checked_convert(); }\n",
            "E_TYPE",
        )
        # 4. Wrong integer width
        self.assert_check_error(
            "module t;\nfn main() -> void { let x: i32[ms] = 5[ms]; let _ = x.checked_convert::<i64[s]>(); }\n",
            "E_TYPE",
        )
        # 5. Non-integer target
        self.assert_check_error(
            "module t;\nfn main() -> void { let x: i32[ms] = 5[ms]; let _ = x.round_convert::<f64[s]>(RoundingMode::Trunc); }\n",
            "E_TYPE",
        )
        # 6. Incompatible dimensions / semantic quantities (mGy vs mSv)
        self.assert_check_error(
            "module t;\nfn main() -> void { let x: i32[mGy] = 5[mGy]; let _ = x.checked_convert::<i32[mSv]>(); }\n",
            "E_UNIT",
        )
        # 7. Offset-origin unit (Cel -> K)
        self.assert_check_error(
            "module t;\nfn main() -> void { let x: i32[Cel] = 5[Cel]; let _ = x.round_convert::<i32[K]>(RoundingMode::Trunc); }\n",
            "E_UNIT",
        )
        # 8. RoundingMode arg type mismatch
        self.assert_check_error(
            "module t;\nfn main() -> void { let x: i32[ms] = 5[ms]; let _ = x.round_convert::<i32[s]>(1); }\n",
            "E_TYPE",
        )
        # 9. Opaque RoundingMode display / cast / shadowed type / unknown variant / non-exhaustive match
        self.assert_check_error(
            "module t;\nfn main() -> void { io::println(RoundingMode::HalfUp); }\n",
            "E_TYPE",
        )
        self.assert_check_error(
            "module t;\nfn main() -> void { let _ = RoundingMode::HalfUp as i32; }\n",
            "E_TYPE",
        )
        self.assert_check_error(
            "module t;\nenum RoundingMode { A }\nfn main() -> void {}\n",
            "E_NAME",
        )
        self.assert_check_error(
            "module t;\nfn main() -> void { let _ = RoundingMode::Bogus; }\n",
            "E_NAME",
        )
        self.assert_check_error(
            "module t;\nfn main() -> void { let m: RoundingMode = RoundingMode::Trunc; match m { RoundingMode::Trunc => 1, _ => 0 }; match m { RoundingMode::Trunc => 1 }; }\n",
            "E_MATCH",
            "RoundingMode::Floor",
        )


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0], *[a for a in sys.argv[1:] if a.startswith("-")]])
