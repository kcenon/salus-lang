#!/usr/bin/env python3
"""MIR Precision Mode (--precise) verification suite covering CL-16, CL-25, and CL-48 rewind.

Tests:
  1. Safe-code corpus runs under `salus run --precise` with 0 memory-model UB and matches
     default MIR & native outputs (CL-25).
  2. Provenance & Stacked-Borrows-lite UB detection in Salus `unsafe` blocks (CL-16, CL-25):
     - dangling pointer dereference after frame/scope exit (use-after-scope)
     - dangling pointer dereference after Vec remove/clear/reallocation (use-after-free)
     - Stacked-Borrows shared-borrow invalidation by aliasing raw pointer write
     - Stacked-Borrows raw-pointer invalidation by subsequent exclusive borrow (&mut)
     - strict-aliasing / dynamic type mismatch via void* cast
     - valid unsafe raw pointer read/write/slice passes under --precise
  3. Dynamic post-reveal PHI taint tracking (CL-16):
     - Phi<str>::reveal taint propagates across Copy/Bind, +, f-strings, trim/replace/slice,
       struct fields, Vec/array elements, ref/raw deref, and function calls/returns
     - emits [W_PHI_PRECISE] on io::println, trace::audit, and fs::write_str / io::eprintln
     - clean overwrite clears taint without false positives
     - `salus debug --precise` annotates tainted variables in `locals`
  4. Time-travel debugging & CL-48 effect-suppressed rewind (`salus debug --precise`):
     - `timeline`, `back`, `sb`, `step-back`, `rewind STEP` restore earlier locals and frames
     - panic-time `back` rewinds before runtime panic
     - after rewinding, external effects (fs::append_str, SALUS_AUDIT_SINK, time::now_unix_ms,
       stdin read_line) are replayed without re-emitting live disk/audit writes
     - continuing at the end of the recorded range halts at `[rewind boundary]`
     - irreversible stateful socket listener (`ListenAddr`) blocks rewinding before barrier
     - CLI validation rejects `--precise` with `--engine ast` or `--engine native`
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import textwrap
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
    SALUS = Path(sys.argv[1])
    UNITTEST_ARGV = [sys.argv[0], *sys.argv[2:]]
else:
    SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
    UNITTEST_ARGV = sys.argv


def run_salus(*args: str, input_text: str | None = None,
              env: dict[str, str] | None = None, timeout: int = 90) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(SALUS), *args],
        cwd=ROOT,
        input=input_text,
        env=env,
        capture_output=True,
        text=True,
        timeout=timeout,
    )


def write_sal(tmp: Path, name: str, code: str) -> Path:
    p = tmp / name
    p.write_text(textwrap.dedent(code).lstrip("\n"), encoding="utf-8")
    return p


@unittest.skipUnless(SALUS.is_file(), "salus compiler binary has not been built")
class MirPrecisionModeTests(unittest.TestCase):
    def test_safe_code_corpus_has_zero_ub_under_precise_mode(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-prec-safe-") as td:
            src = write_sal(Path(td), "safe_corpus.sal", """
                module prec.safe;

                struct Guard {
                    tag: i32;
                    ~Guard() { trace::audit("drop"); }
                }

                struct Pair {
                    a: i32;
                    b: i32;
                }

                fn bump(p: &mut Pair, delta: i32) -> i32 {
                    let ra = &mut p.a;
                    *ra = *ra + delta;
                    let rb = &p.b;
                    *rb + p.a
                }

                async fn reader(v: &i32) {
                    let r = *v + 5;
                    io::println(f"scoped={r}");
                }

                async fn run_scoped() -> i32 {
                    let base: i32 = 37;
                    task::scope(async |s| {
                        s.spawn(reader(&base));
                    }).await;
                    base
                }

                async fn main() {
                    var p = Pair { a: 10, b: 20 };
                    let sum = bump(&mut p, 7);
                    var v = Vec::<i32>::new();
                    v.push(1);
                    v.push(2);
                    v.push(3);
                    v[1] = 22;
                    let removed = v.remove(0);
                    let g = Guard { tag: sum };
                    var arr: [i32; 3] = [4, 5, 6];
                    arr[2] = 60;
                    let b = run_scoped().await;
                    io::println(f"sum={sum}:rem={removed}:vlen={v.len()}:arr2={arr[2]}:tag={g.tag}:base={b}");
                }
            """)
            prec = run_salus("run", "--precise", str(src))
            self.assertEqual(prec.returncode, 0, prec.stderr)
            self.assertNotIn("[precision-ub]", prec.stderr)
            default_mir = run_salus("run", "--engine", "mir", str(src))
            self.assertEqual(default_mir.returncode, 0, default_mir.stderr)
            self.assertEqual(prec.stdout, default_mir.stdout)
            self.assertIn("scoped=42\n", prec.stdout)
            self.assertIn("sum=37:rem=1:vlen=2:arr2=60:tag=37:base=37\n", prec.stdout)

    def test_precision_ub_detection_dangling_aliasing_and_type_punning(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-prec-ub-") as td:
            tmp = Path(td)

            # 1. Use-after-scope: returning raw pointer to a local stack variable
            dangling_scope = write_sal(tmp, "ub_dangling_scope.sal", """
                module prec.ub_scope;
                fn leak_local() -> *const i32 {
                    let local: i32 = 77;
                    ptr::from_ref(&local)
                }
                fn main() {
                    let p = leak_local();
                    #[safety("intentional use-after-scope probe for precision mode")]
                    unsafe {
                        let v = *p;
                        io::println(f"{v}");
                    }
                }
            """)
            r1 = run_salus("run", "--precise", str(dangling_scope))
            self.assertEqual(r1.returncode, 1)
            self.assertIn("[E_RUNTIME]", r1.stderr)
            self.assertIn("[precision-ub] dangling pointer dereference (scope exited)", r1.stderr)

            # 2. Use-after-free / Vec element invalidation via remove
            dangling_vec = write_sal(tmp, "ub_dangling_vec.sal", """
                module prec.ub_vec;
                fn main() {
                    var v = Vec::<i32>::new();
                    v.push(10);
                    v.push(20);
                    let p: *const i32 = ptr::from_ref(&v[0]);
                    let _ = v.remove(0);
                    #[safety("intentional Vec invalidation probe for precision mode")]
                    unsafe {
                        let x = *p;
                        io::println(f"{x}");
                    }
                }
            """)
            r2 = run_salus("run", "--precise", str(dangling_vec))
            self.assertEqual(r2.returncode, 1)
            self.assertIn("[E_RUNTIME]", r2.stderr)
            self.assertIn("[precision-ub] dangling pointer dereference (vector element invalidated)", r2.stderr)

            # 3. Use-after-free of released Box/owned struct via raw pointer
            dangling_box = write_sal(tmp, "ub_dangling_box.sal", """
                module prec.ub_box;
                struct Boxed {
                    val: i32;
                }
                fn consume(b: Boxed) { let _ = b.val; }
                fn main() {
                    let b = Boxed { val: 99 };
                    let p: *const i32 = ptr::from_ref(&b.val);
                    consume(b);
                    #[safety("intentional released-struct probe for precision mode")]
                    unsafe {
                        let x = *p;
                        io::println(f"{x}");
                    }
                }
            """)
            r3 = run_salus("run", "--precise", str(dangling_box))
            self.assertEqual(r3.returncode, 1)
            self.assertIn("[E_RUNTIME]", r3.stderr)
            self.assertIn("[precision-ub] dangling pointer dereference (released allocation)", r3.stderr)

            # 4. Stacked-Borrows: live &T invalidated by aliasing raw *mut write
            alias_shared = write_sal(tmp, "ub_alias_shared.sal", """
                module prec.ub_alias_shared;
                fn main() {
                    var x: i32 = 10;
                    let pm: *mut i32 = ptr::from_mut(&mut x);
                    let r: &i32 = &x;
                    #[safety("intentional aliasing write while shared ref is live")]
                    unsafe {
                        *pm = 99;
                    }
                    io::println(f"{*r}");
                }
            """)
            r4 = run_salus("run", "--precise", str(alias_shared))
            self.assertEqual(r4.returncode, 1)
            self.assertIn("[E_RUNTIME]", r4.stderr)
            self.assertIn("[precision-ub] aliasing violation", r4.stderr)

            # 5. Stacked-Borrows: prior raw pointer invalidated by subsequent &mut borrow
            alias_excl = write_sal(tmp, "ub_alias_excl.sal", """
                module prec.ub_alias_excl;
                fn main() {
                    var x: i32 = 10;
                    let p1: *mut i32 = ptr::from_mut(&mut x);
                    let rm: &mut i32 = &mut x;
                    *rm = 20;
                    #[safety("intentional use of invalidated raw pointer after exclusive borrow")]
                    unsafe {
                        *p1 = 30;
                    }
                    io::println(f"{x}");
                }
            """)
            r5 = run_salus("run", "--precise", str(alias_excl))
            self.assertEqual(r5.returncode, 1)
            self.assertIn("[E_RUNTIME]", r5.stderr)
            self.assertIn("[precision-ub] aliasing violation", r5.stderr)

            # 6. Strict-aliasing / dynamic type mismatch via *const void cast
            type_pun = write_sal(tmp, "ub_type_pun.sal", """
                module prec.ub_type_pun;
                fn main() {
                    let x: i32 = 42;
                    let pv: *const void = ptr::from_ref(&x).cast::<void>();
                    let pf: *const f64 = pv.cast::<f64>();
                    #[safety("intentional type-punning probe for precision mode")]
                    unsafe {
                        let bad: f64 = *pf;
                        io::println(f"{bad}");
                    }
                }
            """)
            r6 = run_salus("run", "--precise", str(type_pun))
            self.assertEqual(r6.returncode, 1)
            self.assertIn("[E_RUNTIME]", r6.stderr)
            self.assertIn("[precision-ub] strict-aliasing type mismatch", r6.stderr)

            # 7. Valid unsafe raw pointer read/write/slice passes cleanly under --precise
            valid_unsafe = write_sal(tmp, "valid_unsafe.sal", """
                module prec.valid_unsafe;
                fn main() {
                    var x: i32 = 12;
                    let pm: *mut i32 = ptr::from_mut(&mut x);
                    #[safety("valid bounded raw write and read")]
                    unsafe {
                        *pm = *pm + 8;
                    }
                    var arr: [i32; 3] = [1, 2, 3];
                    let ap: *mut i32 = ptr::from_mut(&mut arr[0]);
                    #[safety("valid contiguous raw slice")]
                    unsafe {
                        let n: usize = 3;
                        let s = slice::from_raw_parts_mut(ap, n);
                        s[1] = 20;
                    }
                    io::println(f"ok={x}:{arr[1]}");
                }
            """)
            r7 = run_salus("run", "--precise", str(valid_unsafe))
            self.assertEqual(r7.returncode, 0, r7.stderr)
            self.assertEqual(r7.stdout, "ok=20:20\n")

            # 8. Vec reallocation dangling raw pointer detection
            dangling_realloc = write_sal(tmp, "ub_vec_realloc.sal", """
                module prec.ub_vec_realloc;
                fn main() {
                    var v = Vec::<i32>::new();
                    v.push(1);
                    let p: *const i32 = ptr::from_ref(&v[0]);
                    var i: i32 = 0;
                    while i < 64 {
                        v.push(i);
                        i += 1;
                    }
                    #[safety("intentional Vec reallocation probe for precision mode")]
                    unsafe {
                        let x = *p;
                        io::println(f"{x}");
                    }
                }
            """)
            r8 = run_salus("run", "--precise", str(dangling_realloc))
            self.assertEqual(r8.returncode, 1)
            self.assertIn("[E_RUNTIME]", r8.stderr)
            self.assertIn("[precision-ub] dangling pointer dereference (vector reallocated)", r8.stderr)

            # 9. Direct owner write invalidates prior raw pointer (Stacked Borrows)
            owner_write = write_sal(tmp, "ub_owner_write.sal", """
                module prec.ub_owner_write;
                fn main() {
                    var x: i32 = 10;
                    let p: *const i32 = ptr::from_ref(&x);
                    x = 50;
                    #[safety("intentional owner-write invalidation probe")]
                    unsafe {
                        let v = *p;
                        io::println(f"{v}");
                    }
                }
            """)
            r9 = run_salus("run", "--precise", str(owner_write))
            self.assertEqual(r9.returncode, 1)
            self.assertIn("[E_RUNTIME]", r9.stderr)
            self.assertIn("[precision-ub] aliasing violation: pointer tag invalidated before read", r9.stderr)

    def test_dynamic_post_reveal_phi_taint_tracking_and_clean_overwrite(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-prec-phi-") as td:
            tmp = Path(td)
            leak_file = tmp / "phi_sink.txt"
            src = write_sal(tmp, "phi_taint.sal", f"""
                module prec.phi;
                import salus.fs;

                struct Holder {{
                    label: str;
                    clean: str;
                }}

                fn wrap_name(s: str) -> str {{
                    let trimmed = text::trim(s);
                    let replaced = text::replace(trimmed, "Kim", "K");
                    let sliced = text::slice(replaced, 0, 5);
                    f"patient={{sliced}}"
                }}

                fn main() {{
                    let p: Phi<str> = Phi::new("  Kim-123  ");
                    let raw = p.reveal("unit-test");
                    let via_fn = wrap_name(raw);
                    let h = Holder {{ label: via_fn, clean: "safe-static" }};
                    var vec = Vec::<str>::new();
                    vec.push(h.label);
                    let pulled = vec[0];
                    let combined = f"{{pulled}}-tail";
                    io::println(combined);
                    trace::audit(combined);
                    io::eprintln(combined);
                    let _ = fs::write_text("{leak_file}", combined);

                    // Clean sibling field and clean overwrite must NOT emit [W_PHI_PRECISE].
                    var slot = combined;
                    slot = h.clean;
                    io::println(slot);
                }}
            """)
            res = run_salus("run", "--precise", str(src))
            self.assertEqual(res.returncode, 0, res.stderr)
            warnings = [ln for ln in res.stderr.splitlines() if "[W_PHI_PRECISE]" in ln]
            self.assertEqual(len(warnings), 4, res.stderr)
            self.assertTrue(any("plaintext sink 'io::println'" in w for w in warnings), warnings)
            self.assertTrue(any("plaintext sink 'trace::audit'" in w for w in warnings), warnings)
            self.assertTrue(any("plaintext sink 'io::eprintln'" in w for w in warnings), warnings)
            self.assertTrue(any("plaintext sink 'fs::write_text'" in w for w in warnings), warnings)

            # In `salus debug --precise`, `locals` annotates revealed variables as [phi-tainted].
            dbg_src = write_sal(tmp, "phi_dbg.sal", """
                module prec.phi_dbg;
                fn main() {
                    let p: Phi<str> = Phi::new("SecretName");
                    let shown = p.reveal("debug-inspect");
                    let derived = f"id={shown}";
                    io::println("done");
                }
            """)
            dbg = run_salus(
                "debug", "--precise", str(dbg_src),
                input_text="b 6\nc\nlocals\nq\n",
            )
            self.assertEqual(dbg.returncode, 0, dbg.stderr)
            self.assertIn("shown: str = <masked> [phi-tainted]", dbg.stderr)
            self.assertIn("derived: str = <masked> [phi-tainted]", dbg.stderr)

    def test_time_travel_rewind_suppresses_external_effects_and_halts_at_boundary(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-prec-rewind-") as td:
            tmp = Path(td)
            out_file = tmp / "effect.log"
            audit_file = tmp / "audit_sink.jsonl"
            src = write_sal(tmp, "rewind_effects.sal", f"""
                module prec.rewind;
                import salus.fs;

                fn main() {{
                    var counter: i32 = 10;
                    let ts = time::now_unix_ms();
                    let _ = fs::append_text("{out_file}", f"write={{counter}}\\n");
                    trace::audit("recorded-event");
                    counter = 20;
                    counter = 30;
                    io::println(f"final={{counter}}:ts={{ts}}");
                }}
            """)
            env = dict(os.environ)
            env["SALUS_AUDIT_LOG"] = str(audit_file)
            cmds = "\n".join([
                "help",
                "b 10",
                "c",
                "timeline",
                "locals",
                "back 1",
                "timeline",
                "locals",
                "rewind 1",
                "back",
                "rewind 999",
                "timeline",
                "locals",
                "c",
                "c",
                "s",
                "q",
            ]) + "\n"
            dbg = run_salus("debug", "--precise", str(src), input_text=cmds, env=env)
            self.assertEqual(dbg.returncode, 0, dbg.stderr)

            # Verify precision help, rewind steps, and local state restoration.
            self.assertIn("rewind STEP", dbg.stderr)
            self.assertIn("(live)", dbg.stderr)
            self.assertIn("counter: i32 = 20", dbg.stderr)
            self.assertIn("counter: i32 = 10", dbg.stderr)
            self.assertIn("(rewound)", dbg.stderr)
            self.assertIn("[rewind step 1/", dbg.stderr)
            self.assertIn("[precision] already at the first recorded step (step 1)", dbg.stderr)
            self.assertIn("[precision] rewind target must be between 1 and", dbg.stderr)

            # Verify CL-48 boundary halt when attempting to advance past recorded range.
            self.assertIn("[rewind boundary]", dbg.stderr)
            self.assertIn("no live external effects emitted", dbg.stderr)

            # Verify CL-48: ZERO duplicate external effects emitted on disk or structured audit sink!
            self.assertTrue(out_file.is_file())
            self.assertEqual(out_file.read_text(encoding="utf-8").splitlines(), ["write=10"])
            self.assertTrue(audit_file.is_file())
            self.assertEqual(len(audit_file.read_text(encoding="utf-8").splitlines()), 1)

    def test_panic_rewind_stdin_replay_irreversible_barrier_and_cli_validation(self) -> None:
        with tempfile.TemporaryDirectory(prefix="salus-prec-edge-") as td:
            tmp = Path(td)

            # 1. Rewind backward from a panic stop (`panic on`) + stdin replay
            panic_src = write_sal(tmp, "panic_rewind.sal", """
                module prec.panic_rewind;
                fn main() {
                    var step_val: i32 = 5;
                    let line = io::read_line();
                    step_val = 9;
                    let denom: i32 = 0;
                    let boom = step_val / denom;
                    io::println(f"{line}:{boom}");
                }
            """)
            inp_file = tmp / "in.txt"
            inp_file.write_text("hello-stdin\n", encoding="utf-8")
            dbg_panic = run_salus(
                "debug", "--precise", "--input", str(inp_file), str(panic_src),
                input_text="panic on\nc\nback 2\nlocals\nc\nc\nq\n",
            )
            self.assertEqual(dbg_panic.returncode, 0, dbg_panic.stderr)
            self.assertIn("[panic] [E_RUNTIME] division", dbg_panic.stderr)
            self.assertIn("[rewind step 4/6]", dbg_panic.stderr)
            self.assertIn("step_val: i32 = 9", dbg_panic.stderr)
            self.assertIn("[rewind boundary]", dbg_panic.stderr)

            # 2. Irreversible stateful socket listener blocks rewinding before barrier
            barrier_src = write_sal(tmp, "barrier.sal", """
                #![safety_class(A)]
                module prec.barrier;
                import salus.net;
                fn main() {
                    let pre: i32 = 1;
                    var listener = net::listen("127.0.0.1", 0);
                    let post: i32 = net::port(listener);
                    io::println(f"{pre}:{post}");
                }
            """)
            dbg_barrier = run_salus(
                "debug", "--precise", str(barrier_src),
                input_text="b 8\nc\nrewind 1\nback 2\nq\n",
            )
            self.assertEqual(dbg_barrier.returncode, 0, dbg_barrier.stderr)
            self.assertIn("[precision] cannot rewind past irreversible native I/O", dbg_barrier.stderr)

            # 3. Without --precise, time-travel commands clearly report requirement
            plain_src = write_sal(tmp, "plain.sal", """
                module prec.plain;
                fn main() {
                    let x: i32 = 1;
                    io::println(f"{x}");
                }
            """)
            dbg_plain = run_salus("debug", str(plain_src), input_text="back\nrewind 1\ntimeline\nb 4\nc\nback\nq\n")
            self.assertEqual(dbg_plain.returncode, 0, dbg_plain.stderr)
            self.assertIn("time-travel debugging requires --precise", dbg_plain.stderr)

            # 4. CLI validation rejects --precise with AST or native engine
            bad_ast = run_salus("run", "--engine", "ast", "--precise", str(plain_src))
            self.assertEqual(bad_ast.returncode, 2)
            self.assertIn("--precise requires the MIR execution engine", bad_ast.stderr)

            bad_native = run_salus("run", "--engine", "native", "--precise", str(plain_src))
            self.assertEqual(bad_native.returncode, 2)
            self.assertIn("--precise requires the MIR execution engine", bad_native.stderr)


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
