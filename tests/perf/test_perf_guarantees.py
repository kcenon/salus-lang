"""결정론적 성능 보장 시험 묶음.

벽시계 시간 변동(flake)에 의존하지 않고 컴파일러와 네이티브 코드의 구조적 성능 보장을 검증한다:
1. CL-17: 단위 타입·단위 별칭·단위 다형 함수의 LLVM IR 제로 비용 소거 및 최소 환산 명령어.
2. CL-06·CL-73: -O0/-O2 최적화 전후 오버플로·0나눗셈·패닉 경계 효과 순서 보존과 cold noreturn 패닉 힌트.
3. 컴파일러 선형 스케일링: 함수 수, 단형화 중복 제거, #[derive(Clone)] 필드 수, concept/impl, 오류 복구 종료.
4. 유계 메모리·자원: 윈도우 병렬 CPU 잡(--job-stats)의 상수 메모리 상한 및 MIR 프레임 풀링 언와인드 일치.
"""

from __future__ import annotations

from contextlib import redirect_stdout
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import bench  # noqa: E402

SALUS = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else ROOT / "compiler/prototype/build/salus"
RUNTIME_ARCHIVE = SALUS.parent / "libsalus_rt.a"
CLANGXX = os.environ.get("SALUS_CLANGXX") or "clang++"


def run_salus(*args: str, timeout: float = 30.0) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(SALUS), *args],
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def extract_function_bodies(ir_text: str) -> dict[str, list[str]]:
    """사용자 함수 본문에서 소스 열, 진단 문자열 상수와 디버그 메타데이터의 식별 번호를 정규화한다."""
    bodies: dict[str, list[str]] = {}
    current: str | None = None
    # 단형화 순서에 따라 같은 명령에 붙은 소스 위치의 메타데이터 번호가 달라진다.
    debug_id = re.compile(r"(!dbg !)\d+\b")
    col_re = re.compile(r"(call void @salus_(?:fail|raise)\(ptr )@\.str\.\d+(, i32 \d+, i32 )\d+(, ptr )@\.str\.\d+(\))")
    guard_re = re.compile(
        r"((?:call|invoke) void @salus_check_call(?:_fail)?\(i32 %depth, ptr )@\.str\.\d+(, ptr )@\.str\.\d+(, i32 \d+, i32 )\d+(\))"
    )
    for line in ir_text.splitlines():
        if line.startswith("define ") and "@salus.fn." in line:
            m = re.search(r"@(salus\.fn\.\d+)", line)
            assert m is not None
            current = m.group(1)
            bodies[current] = [debug_id.sub(r"\g<1>LOC", line)]
            continue
        if current is not None:
            normalized = col_re.sub(r"\g<1>@.str.SRC\g<2>COL\g<3>@.str.MSG\g<4>", line)
            normalized = guard_re.sub(r"\g<1>@.str.NAME\g<2>@.str.SRC\g<3>COL\g<4>", normalized)
            bodies[current].append(debug_id.sub(r"\g<1>LOC", normalized))
            if line == "}":
                current = None
    return bodies


def build_with_opt(ir_text: str, td: Path, name: str, opt_flag: str) -> Path:
    ir_path = td / f"{name}.ll"
    exe_path = td / f"{name}_{opt_flag.lstrip('-')}"
    ir_path.write_text(ir_text, encoding="utf-8")
    proc = subprocess.run(
        [CLANGXX, opt_flag, "-x", "ir", str(ir_path), "-x", "none", str(RUNTIME_ARCHIVE), "-pthread", "-o", str(exe_path)],
        capture_output=True,
        text=True,
        timeout=60.0,
    )
    if proc.returncode != 0:
        raise AssertionError(f"clang++ {opt_flag} failed:\n{proc.stderr}")
    return exe_path


class BenchmarkEvidenceTests(unittest.TestCase):
    def test_live_report_validates_all_workloads_and_records_the_measured_build(self):
        with tempfile.TemporaryDirectory() as tmp, redirect_stdout(io.StringIO()):
            path = Path(tmp) / "benchmark.json"
            self.assertEqual(
                bench.main(["--compiler", str(SALUS), "--runs", "1", "--enforce-ceilings", "--json", str(path)]),
                0,
            )
            report = json.loads(path.read_bytes())
        for name, source in (("compiler", SALUS), ("runtime", RUNTIME_ARCHIVE)):
            self.assertEqual(report["meta"][name + "_sha256"], hashlib.sha256(source.read_bytes()).hexdigest())
        self.assertEqual(set(report["engines"]), {name for name, _, _ in bench.ENGINE_WORKLOADS})
        for workload in report["engines"].values():
            for engine in ("ast", "mir", "native"):
                self.assertEqual(len(workload[engine]["samples_ms"]), 1)
                self.assertGreater(workload[engine]["peak_rss_kib"], 0)
        for workers, run in report["parallel"]["by_workers"].items():
            self.assertEqual(len(run["samples_ms"]), 1)
            self.assertEqual(run["sample_stats"], [run["stats"]])
            self.assertEqual((run["stats"]["workers"], run["stats"]["dispatched"]), (int(workers), 4))
            self.assertGreater(run["peak_rss_kib"], 0)
        for cmd_name in ("check", "emit_llvm"):
            self.assertGreater(report["compiler"][cmd_name]["peak_rss_kib"], 0)
        self.assertEqual(bench.check_perf_ceilings(report), [])
        baseline = {"engines": {"array_write": {"source_sha256": "different"}}}
        with redirect_stdout(io.StringIO()) as out:
            bench.print_report(report, baseline)
        self.assertIn("omitted (different workload source)", out.getvalue())

    def test_perf_ceilings_reject_latency_rss_and_scaling_regressions(self):
        base = {
            "meta": {"cpu_count": 4},
            "engines": {
                "unit_loop": {
                    "native_build_ms": 200.0,
                    "ast_vs_native_x": 5.0,
                    "ast": {"median_ms": 50.0, "peak_rss_kib": 16384.0},
                    "mir": {"median_ms": 15.0, "peak_rss_kib": 16384.0},
                    "native": {"median_ms": 10.0, "peak_rss_kib": 4096.0},
                }
            },
            "parallel": {
                "by_workers": {
                    "1": {"median_ms": 250.0, "peak_rss_kib": 8192.0},
                    "2": {"median_ms": 140.0, "speedup_vs_1w": 1.79, "peak_rss_kib": 8192.0},
                }
            },
            "compiler": {
                "check": {"median_ms": 10.0, "peak_rss_kib": 16384.0},
                "emit_llvm": {"median_ms": 20.0, "peak_rss_kib": 16384.0},
            },
        }
        self.assertEqual(bench.check_perf_ceilings(base), [])

        import copy
        for mutator, needle in (
            (lambda r: r["engines"]["unit_loop"]["native"].__setitem__("median_ms", 9999.0), "native.median_ms"),
            (lambda r: r["engines"]["unit_loop"]["mir"].__setitem__("peak_rss_kib", 999999.0), "mir.peak_rss_kib"),
            (lambda r: r["engines"]["unit_loop"].__setitem__("ast_vs_native_x", 0.9), "ast_vs_native_x"),
            (lambda r: r["parallel"]["by_workers"]["2"].__setitem__("speedup_vs_1w", 0.8), "speedup_vs_1w"),
            (lambda r: r["compiler"]["emit_llvm"].__setitem__("median_ms", 9999.0), "emit_llvm.median_ms"),
        ):
            regressed = copy.deepcopy(base)
            mutator(regressed)
            violations = bench.check_perf_ceilings(regressed)
            self.assertTrue(any(needle in v for v in violations), f"missing {needle} in {violations}")

    def test_percentile_uses_nearest_rank_and_exposes_measurement_order(self):
        samples = list(range(12, 0, -1))
        summary = bench.summarize(samples)
        self.assertEqual(summary["p95_ms"], 12)
        self.assertEqual(summary["median_ms"], 6.5)
        self.assertEqual(summary["samples_ms"], samples)

    def test_compiler_benchmark_needs_rejection_and_real_ir(self):
        for code, error, message in ((0, "", "invalid input"), (1, "[E_TYPE]", "incomplete LLVM")):
            result = subprocess.CompletedProcess([], code, "", error)
            with self.subTest(code=code), tempfile.TemporaryDirectory() as tmp, \
                    patch.object(bench.subprocess, "run", return_value=result), \
                    patch.object(bench, "timed_run", return_value=(1, "", "")):
                with self.assertRaisesRegex(RuntimeError, message):
                    bench.bench_compiler(SALUS, 1, Path(tmp))

    def test_missing_git_is_not_a_benchmark_failure(self):
        with patch.object(bench.subprocess, "run", side_effect=FileNotFoundError):
            self.assertEqual(bench.git_head(), "unknown")

    def test_parallel_warmup_is_checked_against_a_fixed_answer(self):
        self.assertEqual(bench.PARALLEL_EXPECTED, "3999470")
        build = subprocess.CompletedProcess([], 0, "", "")
        wrong = subprocess.CompletedProcess([], 0, "0\n", "")
        with tempfile.TemporaryDirectory() as tmp, patch.object(bench.subprocess, "run", side_effect=[build, wrong]):
            with self.assertRaisesRegex(RuntimeError, "output mismatch"):
                bench.bench_parallel(SALUS, 1, Path(tmp))

    def test_parallel_samples_require_one_matching_pool_summary(self):
        valid = "job-pool workers=2 dispatched=4 peak-active=2 peak-pending=4 peak-capture-bytes=224"
        self.assertEqual(bench.job_stats("job-sample task=1\n" + valid + "\n", 2)["peak_active"], 2)
        for bad in ("", valid + "\n" + valid, valid + "x", valid.replace("workers=2", "workers=1"),
                    valid.replace("dispatched=4", "dispatched=3"), valid.replace("active=2", "active=0"),
                    valid.replace("active=2", "active=3"), valid.replace("pending=4", "pending=0"),
                    valid.replace("pending=4", "pending=5"), valid.replace("bytes=224", "bytes=0"),
                    valid.replace("bytes=224", "bytes=67108865")):
            with self.subTest(summary=bad), self.assertRaises(RuntimeError):
                bench.job_stats(bad, 2)

    def test_missing_stats_cannot_reuse_a_previous_sample(self):
        valid = "job-pool workers=1 dispatched=4 peak-active=1 peak-pending=4 peak-capture-bytes=224"
        responses = [(1, "", ""), (1, "3999470", valid), (2, "3999470", valid), (3, "3999470", "")]
        with tempfile.TemporaryDirectory() as tmp, patch.object(bench, "timed_run", side_effect=responses):
            with self.assertRaisesRegex(RuntimeError, "job-pool"):
                bench.bench_parallel(SALUS, 2, Path(tmp))


class ZeroCostUnitsIRTests(unittest.TestCase):
    def test_debug_ids_do_not_mask_instruction_differences(self) -> None:
        ir = "define internal double @salus.fn.0() !dbg !2 {\n  %t0 = fadd double %x, %x, !dbg !6\n}"
        body = extract_function_bodies(ir)
        self.assertEqual(body, extract_function_bodies(ir.replace("!6", "!10")))
        for old, new in (("fadd", "fmul"), ("%x,", "%y,"), (", !dbg !6", "")):
            with self.subTest(old=old):
                self.assertNotEqual(body, extract_function_bodies(ir.replace(old, new)))

    def emit_ir(self, source: str, filename: str = "case.sal") -> str:
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / filename
            path.write_text(source, encoding="utf-8")
            proc = run_salus("emit-llvm", str(path))
            self.assertEqual(proc.returncode, 0, f"emit-llvm failed:\n{proc.stderr}")
            return proc.stdout

    def test_f64_unit_arithmetic_matches_raw_f64_ir(self) -> None:
        raw_ir = self.emit_ir(
            "module m;\n"
            "fn compute(a: f64, b: f64) -> f64 {\n"
            "    var acc: f64 = a;\n"
            "    var i: i32 = 0;\n"
            "    while i < 10 {\n"
            "        acc = acc + b * 2.0 - 0.5;\n"
            "        i += 1;\n"
            "    }\n"
            "    acc\n"
            "}\n"
            "fn main() { let _ = compute(1.5, 2.5); }\n"
        )
        unit_ir = self.emit_ir(
            "module m;\n"
            "fn compute(a: f64[mg], b: f64[mg]) -> f64[mg] {\n"
            "    var acc: f64[mg] = a;\n"
            "    var i: i32 = 0;\n"
            "    while i < 10 {\n"
            "        acc = acc + b * 2.0 - 0.5[mg];\n"
            "        i += 1;\n"
            "    }\n"
            "    acc\n"
            "}\n"
            "fn main() { let _ = compute(1.5[mg], 2.5[mg]); }\n"
        )
        self.assertEqual(extract_function_bodies(raw_ir), extract_function_bodies(unit_ir))

    def test_i32_unit_arithmetic_matches_raw_i32_ir(self) -> None:
        raw_ir = self.emit_ir(
            "module m;\n"
            "fn step(a: i32, b: i32) -> i32 { a + b + 5 }\n"
            "fn main() { let _ = step(10, 20); }\n"
        )
        unit_ir = self.emit_ir(
            "module m;\n"
            "fn step(a: i32[ms], b: i32[ms]) -> i32[ms] { a + b + 5[ms] }\n"
            "fn main() { let _ = step(10[ms], 20[ms]); }\n"
        )
        self.assertEqual(extract_function_bodies(raw_ir), extract_function_bodies(unit_ir))

    def test_unit_conversions_emit_minimal_ops(self) -> None:
        ir = self.emit_ir(
            "module m;\n"
            "fn to_mg(x: f64[g]) -> f64[mg] { x as f64[mg] }\n"
            "fn to_k(x: f64[Cel]) -> f64[K] { x as f64[K] }\n"
            "fn to_ms(x: i32[s]) -> i32[ms] { x as i32[ms] }\n"
            "fn main() {\n"
            "    let _ = to_mg(1.5[g]);\n"
            "    let _ = to_k(37.0[Cel]);\n"
            "    let _ = to_ms(2[s]);\n"
            "}\n"
        )
        bodies = extract_function_bodies(ir)
        # @salus.fn.0 = to_mg: 정확히 fmul 1회, fadd 0회
        mg_body = "\n".join(bodies["salus.fn.0"])
        self.assertEqual(mg_body.count(" fmul double "), 1)
        self.assertEqual(mg_body.count(" fadd double "), 0)
        self.assertNotIn("@salus_owned_new", mg_body)

        # @salus.fn.1 = to_k: 정확히 fadd 1회, fmul 0회
        k_body = "\n".join(bodies["salus.fn.1"])
        self.assertEqual(k_body.count(" fadd double "), 1)
        self.assertEqual(k_body.count(" fmul double "), 0)
        self.assertNotIn("@salus_owned_new", k_body)

        # @salus.fn.2 = to_ms: 정확히 mul nsw i64 1회
        ms_body = "\n".join(bodies["salus.fn.2"])
        self.assertEqual(ms_body.count(" mul nsw i64 "), 1)
        self.assertNotIn("@salus_owned_new", ms_body)

    def test_quantity_polymorphic_function_erases_units(self) -> None:
        raw_ir = self.emit_ir(
            "module m;\n"
            "fn twice(x: f64) -> f64 { x + x }\n"
            "fn main() { let _ = twice(3.5); }\n"
        )
        poly_ir = self.emit_ir(
            "module m;\n"
            "fn twice<Q: Quantity>(x: Q) -> Q { x + x }\n"
            "fn main() { let _ = twice(3.5[mg]); }\n"
        )
        raw_fn0 = extract_function_bodies(raw_ir)["salus.fn.0"]
        poly_bodies = extract_function_bodies(poly_ir)
        # 단형화된 본문 중 double 반환 함수가 raw twice와 동일한 IR을 생성해야 한다.
        double_fns = [body for body in poly_bodies.values() if body[0].startswith("define internal double ")]
        self.assertEqual(len(double_fns), 1)
        self.assertEqual(double_fns[0][1:], raw_fn0[1:])

    def test_unit_alias_and_phi_wrapper_zero_allocation(self) -> None:
        ir = self.emit_ir(
            "module m;\n"
            "fn double_dose(d: f64[ug]) -> f64[ug] { d + d }\n"
            "fn pass_phi(p: Phi<str>) -> Phi<str> { p }\n"
            "fn main() {\n"
            "    let _ = double_dose(12.5[mcg]);\n"
            "    let _ = pass_phi(Phi::new(\"patient-42\"));\n"
            "}\n"
        )
        self.assertNotIn("@salus_owned_new", ir)
        self.assertNotIn("@salus_array_new", ir)

    def test_repr_c_and_f32_i64_unit_erasure(self) -> None:
        raw_ir = self.emit_ir(
            "module m;\n"
            "#[repr(C)]\n"
            "struct Packet { d: f64; t: i32; v: f32; ns: i64; }\n"
            "fn step(p: &Packet) -> f64 { p.d + 1.0 }\n"
            "fn main() { let p = Packet { d: 2.0, t: 3, v: 4.0, ns: 5 }; let _ = step(&p); }\n"
        )
        unit_ir = self.emit_ir(
            "module m;\n"
            "#[repr(C)]\n"
            "struct Packet { d: f64[mg]; t: i32[ms]; v: f32[mL]; ns: i64[ns]; }\n"
            "fn step(p: &Packet) -> f64[mg] { p.d + 1.0[mg] }\n"
            "fn main() { let p = Packet { d: 2.0[mg], t: 3[ms], v: 4.0[mL], ns: 5[ns] }; let _ = step(&p); }\n"
        )
        self.assertEqual(extract_function_bodies(raw_ir), extract_function_bodies(unit_ir))
        self.assertNotIn("@salus_owned_new", unit_ir)
        self.assertNotIn("@salus_owned_cell", unit_ir)


class OptimizationSafetyTests(unittest.TestCase):
    def test_panic_helpers_marked_cold_noreturn(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            path = Path(td) / "panic_hint.sal"
            path.write_text(
                "module m;\n"
                "fn add(a: i32, b: i32) -> i32 { a + b }\n"
                "fn main() { let _ = add(1, 2); }\n",
                encoding="utf-8",
            )
            proc = run_salus("emit-llvm", str(path))
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertIn("declare void @salus_fail(ptr, i32, i32, ptr) cold noreturn", proc.stdout)

    def test_o0_and_o2_preserve_integer_overflow_and_float_div_zero(self) -> None:
        cases = [
            (
                "int_overflow",
                "module m;\n"
                "fn bump(x: i32) -> i32 { x + 1 }\n"
                "fn main() { let _ = bump(2147483647); }\n",
                "i32 overflow",
            ),
            (
                "float_div_zero",
                "module m;\n"
                "fn ratio(a: f64[mg], b: f64[mg]) -> f64 { a / b }\n"
                "fn main() { let _ = ratio(10.0[mg], 0.0[mg]); }\n",
                "division by zero",
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            for name, src, expected_err in cases:
                sal_path = td_path / f"{name}.sal"
                sal_path.write_text(src, encoding="utf-8")
                emitted = run_salus("emit-llvm", str(sal_path))
                self.assertEqual(emitted.returncode, 0, emitted.stderr)
                exe_o0 = build_with_opt(emitted.stdout, td_path, name, "-O0")
                exe_o2 = build_with_opt(emitted.stdout, td_path, name, "-O2")
                exe_o3 = build_with_opt(emitted.stdout, td_path, name, "-O3")
                exe_rel = td_path / f"{name}_release"
                rb = run_salus("build", "--release", "-o", str(exe_rel), str(sal_path))
                self.assertEqual(rb.returncode, 0, rb.stderr)
                r0 = subprocess.run([str(exe_o0)], capture_output=True, text=True, timeout=15.0)
                r2 = subprocess.run([str(exe_o2)], capture_output=True, text=True, timeout=15.0)
                r3 = subprocess.run([str(exe_o3)], capture_output=True, text=True, timeout=15.0)
                r_rel = subprocess.run([str(exe_rel)], capture_output=True, text=True, timeout=15.0)
                self.assertNotEqual(r0.returncode, 0, f"{name} -O0 unexpectedly succeeded")
                self.assertEqual(r0.returncode, r2.returncode, f"{name} exit code mismatch between -O0 and -O2")
                self.assertEqual(r0.returncode, r3.returncode, f"{name} exit code mismatch between -O0 and -O3")
                self.assertEqual(r0.returncode, r_rel.returncode, f"{name} exit code mismatch in --release")
                self.assertIn(expected_err, r0.stderr)
                self.assertEqual(r0.stderr, r2.stderr, f"{name} diagnostic mismatch between -O0 and -O2")
                self.assertEqual(r0.stderr, r3.stderr, f"{name} diagnostic mismatch between -O0 and -O3")

    def test_o0_and_o2_preserve_effect_order_across_panic(self) -> None:
        src = (
            "module m;\n"
            "struct Guard {\n"
            "    tag: i32;\n"
            "    ~Guard() { io::println(f\"drop:{self.tag}\"); trace::audit(f\"audit-drop:{self.tag}\"); }\n"
            "}\n"
            "fn work(x: i32) -> i32 {\n"
            "    let g = Guard { tag: 7 };\n"
            "    io::println(\"before\");\n"
            "    trace::audit(\"audit-before\");\n"
            "    let y = x + 1;\n"
            "    io::println(\"after\");\n"
            "    trace::audit(\"audit-after\");\n"
            "    let _ = g;\n"
            "    y\n"
            "}\n"
            "fn main() { let _ = work(__INPUT__); }\n"
        )
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            for label, val, expect_ok in (("panic", "2147483647", False), ("ok", "41", True)):
                sal_path = td_path / f"effect_{label}.sal"
                sal_path.write_text(src.replace("__INPUT__", val), encoding="utf-8")
                rm = run_salus("run", "--engine", "mir", str(sal_path))
                emitted = run_salus("emit-llvm", str(sal_path))
                self.assertEqual(emitted.returncode, 0, emitted.stderr)
                exe_o0 = build_with_opt(emitted.stdout, td_path, f"effect_{label}", "-O0")
                exe_o2 = build_with_opt(emitted.stdout, td_path, f"effect_{label}", "-O2")
                exe_o3 = build_with_opt(emitted.stdout, td_path, f"effect_{label}", "-O3")
                exe_rel = td_path / f"effect_{label}_rel"
                rb = run_salus("build", "--release", "-o", str(exe_rel), str(sal_path))
                self.assertEqual(rb.returncode, 0, rb.stderr)
                runs = [rm] + [
                    subprocess.run([str(e)], capture_output=True, text=True, timeout=15.0)
                    for e in (exe_o0, exe_o2, exe_o3, exe_rel)
                ]
                expected_lines = ["before", "after", "drop:7"] if expect_ok else ["before", "drop:7"]
                expected_rc = 0 if expect_ok else 1
                for proc in runs:
                    self.assertEqual(proc.returncode, expected_rc)
                    self.assertEqual(proc.stdout.splitlines(), expected_lines)
                    if expect_ok:
                        self.assertEqual(proc.stderr, "audit:audit-before\naudit:audit-after\naudit:audit-drop:7\n")
                # MIR, -O0, -O2, -O3 panic diagnostics match before --release filename normalization
                for proc in runs[1:4]:
                    self.assertEqual(runs[0].stderr, proc.stderr)
                if not expect_ok:
                    self.assertIn("audit:audit-before\naudit:audit-drop:7\n", runs[4].stderr)
                    self.assertIn("i32 overflow", runs[4].stderr)

    def test_o0_and_o3_release_preserve_extern_c_and_audit_across_panic(self) -> None:
        """CL-73: -O0/-O3/--release must not reorder extern C or audit calls across a panic."""
        src = (
            "module cl73_extern;\n"
            "extern \"C\" {\n"
            "    fn puts(s: str) -> i32;\n"
            "}\n"
            "struct UnwindAudit {\n"
            "    ~UnwindAudit() { trace::audit(\"unwind-dtor\"); }\n"
            "}\n"
            "fn call_c(msg: str) {\n"
            "    #[safety(\"puts accepts valid NUL-terminated static str\")]\n"
            "    unsafe { let _ = puts(msg); }\n"
            "}\n"
            "fn run_case(x: i32) -> i32 {\n"
            "    let _g = UnwindAudit {};\n"
            "    call_c(\"ext-before\");\n"
            "    trace::audit(\"pre-panic\");\n"
            "    let y = x + 1;\n"
            "    call_c(\"ext-after\");\n"
            "    trace::audit(\"post-panic\");\n"
            "    y\n"
            "}\n"
            "fn main() { let _ = run_case(__INPUT__); }\n"
        )
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            for label, val, expect_ok in (("panic", "2147483647", False), ("ok", "5", True)):
                sal_path = td_path / f"ext_{label}.sal"
                sal_path.write_text(src.replace("__INPUT__", val), encoding="utf-8")
                emitted = run_salus("emit-llvm", str(sal_path))
                self.assertEqual(emitted.returncode, 0, emitted.stderr)
                exe_o0 = build_with_opt(emitted.stdout, td_path, f"ext_{label}", "-O0")
                exe_o3 = build_with_opt(emitted.stdout, td_path, f"ext_{label}", "-O3")
                exe_rel = td_path / f"ext_{label}_rel"
                rb = run_salus("build", "--release", "-o", str(exe_rel), str(sal_path))
                self.assertEqual(rb.returncode, 0, rb.stderr)
                expected_out = ["ext-before", "ext-after"] if expect_ok else ["ext-before"]
                for exe in (exe_o0, exe_o3, exe_rel):
                    proc = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15.0)
                    self.assertEqual(proc.returncode, 0 if expect_ok else 1)
                    self.assertEqual(proc.stdout.splitlines(), expected_out)
                    if expect_ok:
                        self.assertEqual(proc.stderr, "audit:pre-panic\naudit:post-panic\naudit:unwind-dtor\n")
                    else:
                        self.assertIn("audit:pre-panic\naudit:unwind-dtor\n", proc.stderr)
                        self.assertNotIn("audit:post-panic", proc.stderr)


class CompilerScalingTests(unittest.TestCase):
    def test_function_count_ir_scales_linearly(self) -> None:
        counts: dict[int, int] = {}
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            for n in (100, 400):
                src = (
                    "module m;\n"
                    + "\n".join(f"fn f{i}(x: i32) -> i32 {{ x + {i} }}" for i in range(n))
                    + f"\nfn main() {{ let _ = f{n - 1}(1); }}\n"
                )
                p = td_path / f"fn_{n}.sal"
                p.write_text(src, encoding="utf-8")
                proc = run_salus("emit-llvm", str(p))
                self.assertEqual(proc.returncode, 0, proc.stderr)
                counts[n] = len(proc.stdout.splitlines())
        ratio = counts[400] / counts[100]
        self.assertLessEqual(ratio, 4.5, f"expected linear IR growth (<=4.5x), got {ratio:.2f}x ({counts})")

    def test_quantity_monomorphization_deduplicates_same_unit(self) -> None:
        fn_defs: dict[int, int] = {}
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            for n in (10, 40):
                calls = "\n".join(f"    let r{i} = twice({i}.0[mg]); let _ = r{i};" for i in range(n))
                src = (
                    "module m;\n"
                    "fn twice<Q: Quantity>(x: Q) -> Q { x + x }\n"
                    f"fn main() {{\n{calls}\n}}\n"
                )
                p = td_path / f"qpoly_{n}.sal"
                p.write_text(src, encoding="utf-8")
                proc = run_salus("emit-llvm", str(p))
                self.assertEqual(proc.returncode, 0, proc.stderr)
                fn_defs[n] = sum(1 for line in proc.stdout.splitlines() if line.startswith("define "))
        self.assertEqual(fn_defs[10], fn_defs[40], f"monomorphization duplicated definitions: {fn_defs}")

    def test_concept_impl_and_derive_clone_scale_linearly(self) -> None:
        derive_lines: dict[int, int] = {}
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            for n in (32, 128):
                fields = "\n".join(f"    f{i}: i32;" for i in range(n))
                inits = ", ".join(f"f{i}: {i}" for i in range(n))
                src = (
                    "module m;\n"
                    "#[derive(Clone)]\n"
                    f"struct Big {{\n{fields}\n}}\n"
                    "fn main() {\n"
                    f"    let a = Big {{ {inits} }};\n"
                    "    let b = a.clone();\n"
                    "    let _ = b.f0;\n"
                    "}\n"
                )
                p = td_path / f"derive_{n}.sal"
                p.write_text(src, encoding="utf-8")
                proc = run_salus("emit-llvm", str(p))
                self.assertEqual(proc.returncode, 0, proc.stderr)
                derive_lines[n] = len(proc.stdout.splitlines())
            ratio = derive_lines[128] / derive_lines[32]
            self.assertLessEqual(ratio, 4.5, f"derive(Clone) IR grew super-linearly: {ratio:.2f}x ({derive_lines})")

            # concept/impl 200개 선언과 제네릭 호출이 정상 검사되어야 한다.
            parts = ["module m;", "concept Val { fn get(self) -> i32; }", "fn read<T: Val>(x: T) -> i32 { x.get() }"]
            for i in range(200):
                parts.append(f"struct S{i} {{ v: i32; }}")
                parts.append(f"impl Val for S{i} {{ fn get(self) -> i32 {{ self.v }} }}")
            calls = "\n".join(f"    let r{i} = read(S{i} {{ v: {i} }}); let _ = r{i};" for i in range(200))
            parts.append(f"fn main() {{\n{calls}\n}}")
            p_concept = td_path / "concept_200.sal"
            p_concept.write_text("\n".join(parts) + "\n", encoding="utf-8")
            proc_c = run_salus("check", str(p_concept), timeout=10.0)
            self.assertEqual(proc_c.returncode, 0, proc_c.stderr)

    def test_broken_attribute_impl_recovery_terminates_quickly(self) -> None:
        src = (
            "module m;\n"
            "#[test_only]\n"
            "impl Missing {\n"
            "    fn broken(self) -> i32 { 1 }\n"
            "}\n"
            "fn main() {}\n"
        )
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "broken_impl.sal"
            p.write_text(src, encoding="utf-8")
            proc = run_salus("check", str(p), timeout=2.0)
            self.assertNotEqual(proc.returncode, 0)


class BoundedMemoryTests(unittest.TestCase):
    def test_windowed_parallel_jobs_bound_peak_capture_bytes(self) -> None:
        src = (
            "module m;\n"
            "fn chunk_sum(payload: str) -> i32 {\n"
            "    if payload == \"\" { 0 } else { 1 }\n"
            "}\n"
            "async fn main() {\n"
            "    let window: i32 = 4;\n"
            "    var in_flight: i32 = 0;\n"
            "    var total: i32 = 0;\n"
            "    task::scope(async |s| {\n"
            "        while true {\n"
            "            let line = io::read_line();\n"
            "            if line == \"\" { break; }\n"
            "            s.spawn_parallel(chunk_sum(line));\n"
            "            in_flight += 1;\n"
            "            if in_flight >= window {\n"
            "                total += s.join_next().await;\n"
            "                in_flight -= 1;\n"
            "            }\n"
            "        }\n"
            "        while in_flight > 0 {\n"
            "            total += s.join_next().await;\n"
            "            in_flight -= 1;\n"
            "        }\n"
            "    }).await;\n"
            "    io::println(f\"{total}\");\n"
            "}\n"
        )
        stats_re = re.compile(r"peak-pending=(\d+)\s+peak-capture-bytes=(\d+)")
        peaks: dict[int, tuple[int, int]] = {}
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            p = td_path / "windowed.sal"
            p.write_text(src, encoding="utf-8")
            exe = td_path / "windowed_bin"
            rb = run_salus("build", "-o", str(exe), str(p))
            self.assertEqual(rb.returncode, 0, rb.stderr)
            payload_line = ("A" * 4096) + "\n"
            for chunks in (16, 64):
                inp = td_path / f"in_{chunks}.txt"
                inp.write_text(payload_line * chunks, encoding="utf-8")
                rr = subprocess.run(
                    [str(exe), "--job-workers", "2", "--job-stats", "--input", str(inp)],
                    capture_output=True,
                    text=True,
                    timeout=20.0,
                )
                self.assertEqual(rr.returncode, 0, rr.stderr)
                self.assertEqual(rr.stdout.strip(), str(chunks))
                m = stats_re.search(rr.stderr)
                self.assertIsNotNone(m, f"missing job-pool stats in stderr:\n{rr.stderr}")
                assert m is not None
                peaks[chunks] = (int(m.group(1)), int(m.group(2)))
        self.assertLessEqual(peaks[16][0], 4)
        self.assertLessEqual(peaks[64][0], 4)
        self.assertLessEqual(
            peaks[64][1],
            int(peaks[16][1] * 1.25),
            f"peak capture bytes scaled with total input instead of window: {peaks}",
        )

    def test_mir_frame_pooling_preserves_deep_call_and_unwind(self) -> None:
        src = (
            "module m;\n"
            "struct DropTag {\n"
            "    id: i32;\n"
            "    ~DropTag() { io::println(f\"d{self.id}\"); }\n"
            "}\n"
            "fn recurse(n: i32) -> i32 {\n"
            "    let t = DropTag { id: n };\n"
            "    if n == 0 {\n"
            "        let top: i32 = 2147483647;\n"
            "        let _ = top + 1;\n"
            "        0\n"
            "    } else {\n"
            "        let r = recurse(n - 1);\n"
            "        let _ = t;\n"
            "        r + 1\n"
            "    }\n"
            "}\n"
            "fn main() { let _ = recurse(8); }\n"
        )
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            p = td_path / "unwind.sal"
            p.write_text(src, encoding="utf-8")
            rm = run_salus("run", "--engine", "mir", str(p))
            exe = td_path / "unwind_bin"
            rb = run_salus("build", "-o", str(exe), str(p))
            self.assertEqual(rb.returncode, 0, rb.stderr)
            rn = subprocess.run([str(exe)], capture_output=True, text=True, timeout=15.0)
            self.assertNotEqual(rm.returncode, 0)
            self.assertEqual(rm.returncode, rn.returncode)
            self.assertEqual(rm.stdout, rn.stdout)
            self.assertEqual(rm.stdout.splitlines(), [f"d{i}" for i in range(9)])


class UnboxedAggregatesAndIterativeDropTests(unittest.TestCase):
    def test_unboxed_aggregates_hot_loop_emits_zero_heap_calls(self) -> None:
        src = (
            "module unbox;\n"
            "struct Pair { a: i32; b: f64; }\n"
            "enum Mode { Direct(i32), Scaled(i32, i32), Off }\n"
            "fn bump(p: &mut Pair, m: Mode, xs: [i32; 8], idx: i32) -> i32 {\n"
            "    p.a = p.a + 1;\n"
            "    var copy_xs = xs;\n"
            "    copy_xs[idx] = p.a;\n"
            "    let delta = match m {\n"
            "        Mode::Direct(v) => v,\n"
            "        Mode::Scaled(v, k) => v * k,\n"
            "        Mode::Off => 0,\n"
            "    };\n"
            "    let opt: Option<i32> = Option::Some(copy_xs[idx] + delta);\n"
            "    let opt_v = match opt { Option::Some(v) => v, Option::None => 0 };\n"
            "    let res: Result<i32, Mode> = Result::Ok(opt_v);\n"
            "    let res_v = match res { Result::Ok(v) => v, Result::Err(_) => 0 };\n"
            "    let tup = (res_v, p.b);\n"
            "    tup.0\n"
            "}\n"
            "fn main() {\n"
            "    var p = Pair { a: 0, b: 2.5 };\n"
            "    let xs: [i32; 8] = [1, 2, 3, 4, 5, 6, 7, 8];\n"
            "    var i: i32 = 0;\n"
            "    var acc: i32 = 0;\n"
            "    while i < 1000 {\n"
            "        let mode = if i % 2 == 0 { Mode::Scaled(2, 3) } else { Mode::Direct(6) };\n"
            "        acc += bump(&mut p, mode, xs, i % 8);\n"
            "        i += 1;\n"
            "    }\n"
            "    io::println(f\"{acc} {p.a}\");\n"
            "}\n"
        )
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            p = td_path / "unbox.sal"
            p.write_text(src, encoding="utf-8")
            ir_proc = run_salus("emit-llvm", str(p))
            self.assertEqual(ir_proc.returncode, 0, ir_proc.stderr)
            for forbidden in (
                "@salus_owned_new",
                "@salus_owned_cell",
                "@salus_owned_drop",
                "@salus_array_new",
                "@salus_array_at",
                "@salus_array_for_write",
            ):
                self.assertNotIn(forbidden, ir_proc.stdout)
            self.assertIn("getelementptr inbounds", ir_proc.stdout)

            ra = run_salus("run", "--engine", "ast", str(p))
            rm = run_salus("run", "--engine", "mir", str(p))
            exe_dbg = td_path / "unbox_dbg"
            exe_rel = td_path / "unbox_rel"
            exe_san = td_path / "unbox_san"
            self.assertEqual(run_salus("build", "-o", str(exe_dbg), str(p)).returncode, 0)
            self.assertEqual(run_salus("build", "--release", "-o", str(exe_rel), str(p)).returncode, 0)
            self.assertEqual(run_salus("build", "--sanitize-native", "-o", str(exe_san), str(p)).returncode, 0)
            rd = subprocess.run([str(exe_dbg)], capture_output=True, text=True, timeout=15.0)
            rr = subprocess.run([str(exe_rel)], capture_output=True, text=True, timeout=15.0)
            rs = subprocess.run([str(exe_san)], capture_output=True, text=True, timeout=15.0)
            for proc in (ra, rm, rd, rr, rs):
                self.assertEqual((proc.returncode, proc.stdout, proc.stderr), (0, "506500 1000\n", ""))

    def test_iterative_owned_drop_100k_nodes_without_stack_overflow(self) -> None:
        cpp_harness = """\
#include "native_object.hpp"
#include <atomic>
#include <cstdint>
#include <pthread.h>
#include <vector>

extern "C" void salus_owned_drop(salus::native::Object* ptr, std::int32_t depth);

static std::atomic<int> g_dtors{0};
static void count_dtor(std::int32_t, void*) { g_dtors.fetch_add(1, std::memory_order_relaxed); }

static void* worker(void*) {
    salus::native::Object* head = nullptr;
    for (int i = 0; i < 100000; ++i) {
        auto* node = salus_owned_new(1, count_dtor, nullptr, 1, 1);
        *static_cast<void**>(salus_owned_cell(node, 0)) = head;
        salus_owned_tag(node, 0, 1); // OwnedChild::Owned
        head = node;
    }
    salus_owned_drop(head, 0);

    auto* payload = salus_owned_new(1, count_dtor, nullptr, 1, 1);
    auto* a1 = salus_arc_wrap(payload);
    auto* a2 = salus_arc_clone(a1);
    if (a1 != payload || a2 != payload || salus_arc_borrow(a2) != payload) return (void*)1;
    salus_owned_drop(a1, 0);
    if (g_dtors.load() != 100000) return (void*)2;
    salus_owned_drop(a2, 0);
    return g_dtors.load() == 100001 ? nullptr : (void*)3;
}

int main() {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    pthread_t th;
    if (pthread_create(&th, &attr, worker, nullptr) != 0) return 10;
    void* ret = nullptr;
    pthread_join(th, &ret);
    pthread_attr_destroy(&attr);
    return ret == nullptr ? 0 : 1;
}
"""
        with tempfile.TemporaryDirectory() as td:
            td_path = Path(td)
            cpp_file = td_path / "drop100k.cpp"
            exe = td_path / "drop100k"
            cpp_file.write_text(cpp_harness, encoding="utf-8")
            comp = subprocess.run(
                [CLANGXX, "-std=c++20", "-O2",
                 f"-I{ROOT / 'compiler/prototype'}",
                 *(f"-I{ROOT / 'compiler/prototype' / layer}" for layer in ("frontend", "typeck", "mir", "codegen", "runtime", "cli")),
                 str(cpp_file), str(RUNTIME_ARCHIVE), "-pthread", "-o", str(exe)],
                capture_output=True, text=True, timeout=60.0,
            )
            self.assertEqual(comp.returncode, 0, comp.stderr)
            res = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30.0)
            self.assertEqual(res.returncode, 0, res.stderr)

            sal_file = td_path / "nodes100k.sal"
            sal_file.write_text(
                "module nodes100k;\n"
                "struct ChainNode {\n"
                "    val: i32;\n"
                "    ~ChainNode() { }\n"
                "    fn read(&self) -> i32 { self.val }\n"
                "}\n"
                "fn main() {\n"
                "    var nodes: Vec<ChainNode> = Vec::<ChainNode>::new();\n"
                "    var i: i32 = 0;\n"
                "    while i < 100000 {\n"
                "        nodes.push(ChainNode { val: i });\n"
                "        i += 1;\n"
                "    }\n"
                "    let shared: Arc<ChainNode> = Arc::new(ChainNode { val: 42 });\n"
                "    let shared2: Arc<ChainNode> = shared.clone();\n"
                "    io::println(f\"{nodes.len()} {shared2.read()}\");\n"
                "}\n",
                encoding="utf-8",
            )
            sal_bin = td_path / "tree100k_bin"
            rb = run_salus("build", "-o", str(sal_bin), str(sal_file))
            self.assertEqual(rb.returncode, 0, rb.stderr)
            rr = subprocess.run([str(sal_bin)], capture_output=True, text=True, timeout=30.0)
            self.assertEqual((rr.returncode, rr.stdout), (0, "100000 42\n"), rr.stderr)
            san_bin = td_path / "tree100k_san"
            rsb = run_salus("build", "--sanitize-native", "-o", str(san_bin), str(sal_file))
            self.assertEqual(rsb.returncode, 0, rsb.stderr)
            rsr = subprocess.run([str(san_bin)], capture_output=True, text=True, timeout=30.0)
            self.assertEqual((rsr.returncode, rsr.stdout), (0, "100000 42\n"), rsr.stderr)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0], *sys.argv[2:]])
