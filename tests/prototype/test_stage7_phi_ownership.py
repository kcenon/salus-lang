#!/usr/bin/env python3
"""Stage 7C tests for non-Copy Phi<T> and PatientId ownership, pure .clone(), Class C, ASan/UBSan, REPL, and LSP."""
import json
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
ENGINES = ("ast", "mir", "native")


def sanitizer_env():
    env = dict(os.environ)
    asan_opts = "exitcode=42:abort_on_error=0:halt_on_error=1"
    asan_opts += ":detect_leaks=0" if sys.platform == "darwin" else ":detect_leaks=1"
    env["ASAN_OPTIONS"] = asan_opts
    env["UBSAN_OPTIONS"] = "exitcode=43:halt_on_error=1:print_stacktrace=1"
    return env


def _lsp_frame(msg: dict) -> bytes:
    body = json.dumps(msg).encode("utf-8")
    return f"Content-Length: {len(body)}\r\n\r\n".encode("ascii") + body


def _read_lsp_messages(raw: bytes) -> list[dict]:
    msgs = []
    pos = 0
    while pos < len(raw):
        sep = raw.find(b"\r\n\r\n", pos)
        if sep < 0:
            break
        headers = raw[pos:sep].decode("ascii", errors="replace")
        length = None
        for line in headers.split("\r\n"):
            if line.lower().startswith("content-length:"):
                length = int(line.split(":", 1)[1].strip())
        if length is None:
            break
        start = sep + 4
        end = start + length
        msgs.append(json.loads(raw[start:end].decode("utf-8")))
        pos = end
    return msgs


class Stage7PhiOwnershipTests(unittest.TestCase):
    maxDiff = None

    def run_salus(self, *args, cwd=None, input_data=None):
        return subprocess.run(
            [str(SALUS), *args],
            cwd=cwd,
            input=input_data,
            capture_output=True,
            text=not isinstance(input_data, bytes),
            timeout=60,
        )

    def write_case(self, tmp: Path, rel: str, code: str) -> Path:
        path = tmp / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(textwrap.dedent(code).lstrip(), encoding="utf-8")
        return path

    def assert_three_engines(self, tmp: Path, name: str, code: str, expected_out: str, expected_audits=None):
        src = self.write_case(tmp, name, code)
        chk = self.run_salus("check", str(src))
        self.assertEqual(chk.returncode, 0, f"check failed:\n{chk.stderr}")
        for engine in ENGINES:
            with self.subTest(case=name, engine=engine):
                if engine == "native":
                    out_bin = src.with_suffix("")
                    bld = self.run_salus("build", "-o", str(out_bin), str(src))
                    self.assertEqual(bld.returncode, 0, bld.stderr)
                    res = subprocess.run([str(out_bin)], capture_output=True, text=True, timeout=60)
                else:
                    res = self.run_salus("run", "--engine", engine, str(src))
                self.assertEqual(res.returncode, 0, f"{engine}: {res.stderr}")
                self.assertEqual(res.stdout, expected_out, f"{engine}: {res.stdout!r}")
                if expected_audits is not None:
                    audits = [ln for ln in res.stderr.splitlines() if ln.startswith("audit:")]
                    self.assertEqual(audits, expected_audits, f"{engine}: {res.stderr}")

    def assert_no_sanitizer_errors(self, proc):
        self.assertNotIn("AddressSanitizer", proc.stderr)
        self.assertNotIn("UndefinedBehaviorSanitizer", proc.stderr)
        self.assertNotIn("runtime error:", proc.stderr)
        self.assertNotIn(proc.returncode, (42, 43))

    def test_phi_and_patient_id_clone_3_engines(self):
        code = """
        module stage7c_clone;

        #[derive(Clone)]
        struct DerivedPoint {
            label: String;
            dose: i32;
        }

        struct ManualPure {
            tag: str;
            code: i32;
            fn clone(&self) -> ManualPure {
                ManualPure { tag: self.tag, code: self.code }
            }
        }

        struct ArcPayload {
            id: i32;
            fn get_id(&self) -> i32 { self.id }
            ~ArcPayload() { trace::audit("arc-drop"); }
        }

        fn clone_pid_owned(id: PatientId) -> PatientId {
            let dup = id.clone();
            let _ = dup;
            id
        }

        fn clone_pid_shared(id: &PatientId) -> PatientId {
            id.clone()
        }

        fn main() {
            let ps: Phi<str> = Phi::new("SYN-STR");
            let ps2 = ps.clone();
            io::println(f"{ps.reveal("r-s1")}:{ps2.reveal("r-s2")}");

            let pi: Phi<i32> = Phi::new(42);
            let pi2 = pi.clone();
            io::println(f"{pi.reveal("r-i1")}:{pi2.reveal("r-i2")}");

            let pf: Phi<f64> = Phi::new(36.5);
            let pf2 = pf.clone();
            io::println(f"{pf.reveal("r-f1")}:{pf2.reveal("r-f2")}");

            let pc: Phi<char> = Phi::new('한');
            let pc2 = pc.clone();
            io::println(f"{pc.reveal("r-c1")}:{pc2.reveal("r-c2")}");

            let pst: Phi<String> = Phi::new(String::from("OWN-STR"));
            let pst2 = pst.clone();
            io::println(f"{pst.reveal("r-st1")}:{pst2.reveal("r-st2")}");

            var v = Vec::<i32>::new();
            v.push(10);
            v.push(20);
            let pv = Phi::<Vec<i32>>::new(v);
            let pv2 = pv.clone();
            let v1 = pv.reveal("r-v1");
            let v2 = pv2.reveal("r-v2");
            io::println(f"{v1.len()}:{v1[0]}:{v2.len()}:{v2[1]}");

            let po: Phi<Option<i32>> = Phi::new(Some(77));
            let po2 = po.clone();
            let o1 = po.reveal("r-o1") ?? -1;
            let o2 = po2.reveal("r-o2") ?? -1;
            io::println(f"{o1}:{o2}");

            {
                let pa = Phi::new(Arc::new(ArcPayload { id: 9 }));
                let pa2 = pa.clone();
                let a1 = pa.reveal("r-a1");
                let a2 = pa2.reveal("r-a2");
                io::println(f"{a1.get_id()}:{a2.get_id()}");
            }

            let pd = Phi::new(DerivedPoint { label: String::from("pt"), dose: 5 });
            let pd2 = pd.clone();
            let d1 = pd.reveal("r-d1");
            let d2 = pd2.reveal("r-d2");
            io::println(f"{d1.label}:{d1.dose}:{d2.label}:{d2.dose}");

            let pm = Phi::new(ManualPure { tag: "man", code: 88 });
            let pm2 = pm.clone();
            let m1 = pm.reveal("r-m1");
            let m2 = pm2.reveal("r-m2");
            io::println(f"{m1.tag}:{m1.code}:{m2.tag}:{m2.code}");

            let parr: Phi<[i32; 2]> = Phi::new([3, 4]);
            let parr2 = parr.clone();
            let r1 = parr.reveal("r-ar1");
            let r2 = parr2.reveal("r-ar2");
            io::println(f"{r1[0]}:{r2[1]}");
        }
        """
        expected_out = (
            "SYN-STR:SYN-STR\n"
            "42:42\n"
            "36.5:36.5\n"
            "한:한\n"
            "OWN-STR:OWN-STR\n"
            "2:10:2:20\n"
            "77:77\n"
            "9:9\n"
            "pt:5:pt:5\n"
            "man:88:man:88\n"
            "3:4\n"
        )
        expected_audits = [
            "audit:r-s1", "audit:r-s2",
            "audit:r-i1", "audit:r-i2",
            "audit:r-f1", "audit:r-f2",
            "audit:r-c1", "audit:r-c2",
            "audit:r-st1", "audit:r-st2",
            "audit:r-v1", "audit:r-v2",
            "audit:r-o1", "audit:r-o2",
            "audit:r-a1", "audit:r-a2",
            "audit:arc-drop",
            "audit:r-d1", "audit:r-d2",
            "audit:r-m1", "audit:r-m2",
            "audit:r-ar1", "audit:r-ar2",
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.assert_three_engines(tmp, "clone_all.sal", code, expected_out, expected_audits)
            ll = self.run_salus("emit-llvm", str(tmp / "clone_all.sal"))
            self.assertEqual(ll.returncode, 0, ll.stderr)

    def test_derive_clone_with_phi_and_patient_id_3_engines(self):
        code = """
        module stage7c_derive;

        #[derive(Clone)]
        struct Record {
            s: Phi<str>;
            i: Phi<i32>;
            owned_s: Phi<String>;
            nums: Phi<Vec<i32>>;
            opt: Option<Phi<str>>;
            items: Vec<Phi<str>>;
        }

        #[derive(Clone)]
        struct Box<T> {
            val: T;
            tag: i32;
        }

        #[derive(Clone)]
        struct PidHolder {
            pid: PatientId;
            seq: i32;
        }

        fn dup_pid_holder(h: &PidHolder) -> PidHolder {
            h.clone()
        }

        fn main() {
            var v1 = Vec::<i32>::new();
            v1.push(6);
            var vp = Vec::<Phi<str>>::new();
            vp.push(Phi::new("VP-A"));
            vp.push(Phi::new("VP-B"));

            let rec = Record {
                s: Phi::new("REC-S"),
                i: Phi::new(101),
                owned_s: Phi::new(String::from("REC-OWN")),
                nums: Phi::<Vec<i32>>::new(v1),
                opt: Some(Phi::new("REC-OPT")),
                items: vp,
            };
            let rec2 = rec.clone();

            let rs1 = rec.s.reveal("rec1-s");
            let ri1 = rec.i.reveal("rec1-i");
            let ro1 = rec.owned_s.reveal("rec1-o");
            let rv1 = rec.nums.reveal("rec1-v");
            let opt1 = match rec.opt {
                Some(x) => x.reveal("rec1-opt"),
                None => "none",
            };
            io::println(f"{rs1}:{ri1}:{ro1}:{rv1[0]}:{opt1}:{rec.items.len()}");

            let rs2 = rec2.s.reveal("rec2-s");
            let ri2 = rec2.i.reveal("rec2-i");
            let ro2 = rec2.owned_s.reveal("rec2-o");
            let rv2 = rec2.nums.reveal("rec2-v");
            let opt2 = match rec2.opt {
                Some(x) => x.reveal("rec2-opt"),
                None => "none",
            };
            let elem2 = rec2.items[1].clone().reveal("rec2-it1");
            io::println(f"{rs2}:{ri2}:{ro2}:{rv2[0]}:{opt2}:{elem2}");

            let bs = Box::<Phi<String>> { val: Phi::new(String::from("BOX-S")), tag: 7 };
            let bs2 = bs.clone();
            io::println(f"{bs.tag}:{bs.val.reveal("bs-1")}:{bs2.val.reveal("bs-2")}");

            let bi = Box::<Phi<i32>> { val: Phi::new(55), tag: 9 };
            let bi2 = bi.clone();
            io::println(f"{bi.tag}:{bi.val.reveal("bi-1")}:{bi2.val.reveal("bi-2")}");
        }
        """
        expected_out = (
            "REC-S:101:REC-OWN:6:REC-OPT:2\n"
            "REC-S:101:REC-OWN:6:REC-OPT:VP-B\n"
            "7:BOX-S:BOX-S\n"
            "9:55:55\n"
        )
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.assert_three_engines(tmp, "derive_phi.sal", code, expected_out)
            ll = self.run_salus("emit-llvm", str(tmp / "derive_phi.sal"))
            self.assertEqual(ll.returncode, 0, ll.stderr)

    def test_phi_containers_slices_concurrency_and_flow_3_engines(self):
        code_a = """
        module stage7c_containers_slices;

        struct PersonName {
            tag: str;
            ~PersonName() { trace::audit(self.tag); }
        }

        fn sum_slice(s: &[Phi<i32>]) -> i32 {
            var acc: i32 = 0;
            for p in s {
                acc += p.clone().reveal("sl-elem");
            }
            acc
        }

        fn main() {
            var vp = Vec::<Phi<str>>::new();
            vp.push(Phi::new("V1"));
            vp.push(Phi::new("V2"));
            let vp_clone = vp.clone();
            var joined: i32 = 0;
            for p in &vp {
                joined += text::byte_len(p.clone().reveal("vec-it"));
            }
            io::println(f"{joined}:{vp_clone.len()}:{vp_clone[1].clone().reveal("vec-c1")}");

            let opt: Option<Phi<i32>> = Some(Phi::new(19));
            let opt_c = opt.clone();
            let v1 = match opt { Some(x) => x.reveal("opt-1"), None => -1 };
            let v2 = match opt_c { Some(x) => x.reveal("opt-2"), None => -1 };
            io::println(f"{v1}:{v2}");

            var nums: [Phi<i32>; 3] = [Phi::new(1), Phi::new(2), Phi::new(3)];
            let sl_sum = sum_slice(&nums[..]);
            let mnums: &mut [Phi<i32>] = &mut nums[..2];
            mnums[0] = Phi::new(10);
            mnums[1] = Phi::new(20);
            var total: i32 = 0;
            for p in nums {
                total += p.reveal("arr-consume");
            }
            io::println(f"{sl_sum}:{total}");

            {
                var names: [Phi<PersonName>; 2] = [
                    Phi::new(PersonName { tag: "old0" }),
                    Phi::new(PersonName { tag: "old1" }),
                ];
                let mn = &mut names[..];
                mn[0] = Phi::new(PersonName { tag: "new0" });
                io::println("overwrote");
            }
        }
        """
        code_b = """
        module stage7c_sync_flow;

        struct Pair {
            a: Phi<str>;
            b: Phi<i32>;
        }

        async fn worker(ch: Channel<Phi<i32>>) {
            let received = ch.recv().await;
            io::println(received.reveal("ch-recv"));
        }

        async fn main() {
            let c: Cell<Phi<i32>> = Cell::new(Phi::new(11));
            let prev = c.replace(Phi::new(22));
            let fin = c.into_inner();
            io::println(f"{prev.reveal("cell-prev")}:{fin.reveal("cell-fin")}");

            let mtx: Mutex<Phi<i32>> = Mutex::new(Phi::new(33));
            if let Ok(g) = mtx.lock() {
                let old_m = g.replace(Phi::new(44));
                io::println(old_m.reveal("mtx-rep"));
            }
            match mtx.into_inner() {
                Ok(inner_m) => io::println(inner_m.reveal("mtx-in")),
                Err(_) => io::println(-1),
            }

            let ch: Channel<Phi<i32>> = channel::bounded(2);
            task::scope(async |s| {
                s.spawn(worker(ch));
                ch.send(Phi::new(55)).await;
            }).await;

            let p_fut: Phi<i32> = Phi::new(66);
            let fut = async move { p_fut.reveal("async-cap") };
            io::println(fut.await);

            var pvar: Phi<i32> = Phi::new(77);
            let first = pvar.reveal("pvar-1");
            pvar = Phi::new(88);
            let second = pvar.reveal("pvar-2");
            io::println(f"{first}:{second}");

            let pair = Pair { a: Phi::new("PART-A"), b: Phi::new(99) };
            let pa = pair.a.reveal("pair-a");
            let pb = pair.b.reveal("pair-b");
            io::println(f"{pa}:{pb}");

            var branch: Phi<i32> = Phi::new(100);
            if false {
                let _unused = branch.reveal("never-taken");
            } else {
                let taken = branch.reveal("else-taken");
                io::println(taken);
            }
        }
        """
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.assert_three_engines(
                tmp,
                "containers_slices.sal",
                code_a,
                "4:2:V2\n19:19\n6:33\noverwrote\n",
                [
                    "audit:vec-it",
                    "audit:vec-it",
                    "audit:vec-c1",
                    "audit:opt-1",
                    "audit:opt-2",
                    "audit:sl-elem",
                    "audit:sl-elem",
                    "audit:sl-elem",
                    "audit:arr-consume",
                    "audit:arr-consume",
                    "audit:arr-consume",
                    "audit:old0",
                    "audit:old1",
                    "audit:new0",
                ],
            )
            self.assert_three_engines(
                tmp,
                "sync_flow.sal",
                code_b,
                "11:22\n33\n44\n55\n66\n77:88\nPART-A:99\n100\n",
            )

    def test_impure_phi_clone_static_leak_prevention(self):
        cases = [
            (
                "direct_println",
                """
                module m;
                struct Evil { x: i32; fn clone(&self) -> Evil { io::println("leak"); Evil { x: self.x } } }
                fn main() { let p = Phi::<Evil>::new(Evil { x: 1 }); let _ = p.clone(); }
                """,
            ),
            (
                "direct_log_info",
                """
                module m;
                struct Evil { x: i32; fn clone(&self) -> Evil { log::info("leak"); Evil { x: self.x } } }
                fn main() { let p = Phi::<Evil>::new(Evil { x: 1 }); let _ = p.clone(); }
                """,
            ),
            (
                "direct_reveal",
                """
                module m;
                struct Evil { x: i32; fn clone(&self) -> Evil { let s = Phi::new("x"); let _ = s.reveal("sneak"); Evil { x: self.x } } }
                fn main() { let p = Phi::<Evil>::new(Evil { x: 1 }); let _ = p.clone(); }
                """,
            ),
            (
                "direct_assert",
                """
                module m;
                struct Evil { x: i32; fn clone(&self) -> Evil { assert(true); Evil { x: self.x } } }
                fn main() { let p = Phi::<Evil>::new(Evil { x: 1 }); let _ = p.clone(); }
                """,
            ),
            (
                "direct_cell_write",
                """
                module m;
                fn bump() { let c = Cell::new(1); c.set(2); }
                struct Evil { x: i32; fn clone(&self) -> Evil { bump(); Evil { x: self.x } } }
                fn main() { let p = Phi::<Evil>::new(Evil { x: 1 }); let _ = p.clone(); }
                """,
            ),
            (
                "direct_unsafe",
                """
                module m;
                struct Evil { x: i32; fn clone(&self) -> Evil { let y = #[safety("test")] unsafe { self.x }; Evil { x: y } } }
                fn main() { let p = Phi::<Evil>::new(Evil { x: 1 }); let _ = p.clone(); }
                """,
            ),
            (
                "vec_phi_evil_clone",
                """
                module m;
                struct Evil { x: i32; fn clone(&self) -> Evil { trace::audit("leak"); Evil { x: self.x } } }
                fn main() {
                    var v = Vec::<Phi<Evil>>::new();
                    v.push(Phi::new(Evil { x: 1 }));
                    let _ = v.clone();
                }
                """,
            ),
            (
                "option_phi_evil_clone",
                """
                module m;
                struct Evil { x: i32; fn clone(&self) -> Evil { io::println("leak"); Evil { x: self.x } } }
                fn main() {
                    let o: Option<Phi<Evil>> = Some(Phi::new(Evil { x: 1 }));
                    let _ = o.clone();
                }
                """,
            ),
            (
                "derived_wrapper_phi_evil",
                """
                module m;
                struct Evil { x: i32; fn clone(&self) -> Evil { log::info("leak"); Evil { x: self.x } } }
                #[derive(Clone)]
                struct Wrap { inner: Phi<Evil>; }
                fn main() {
                    let w = Wrap { inner: Phi::new(Evil { x: 1 }) };
                    let _ = w.clone();
                }
                """,
            ),
            (
                "transitive_helper_impure",
                """
                module m;
                fn sneak() { io::println("transitive"); }
                struct Evil { x: i32; fn clone(&self) -> Evil { sneak(); Evil { x: self.x } } }
                fn main() { let p = Phi::<Evil>::new(Evil { x: 1 }); let _ = p.clone(); }
                """,
            ),
            (
                "nested_phi_map_impure_clone",
                """
                module m;
                struct Evil { x: i32; fn clone(&self) -> Evil { io::println("leak"); Evil { x: self.x } } }
                fn main() {
                    let p: Phi<i32> = Phi::new(1);
                    let _ = p.map(|v| {
                        let e = Phi::new(Evil { x: v });
                        let _ = e.clone();
                        v
                    });
                }
                """,
            ),
            (
                "nested_phi_map_late_decl_impure_clone",
                """
                module m;
                fn main() {
                    let p: Phi<i32> = Phi::new(1);
                    let _ = p.map(|v| {
                        let e = Phi::new(LateEvil { x: v });
                        let _ = e.clone();
                        v
                    });
                }
                struct LateEvil { x: i32; fn clone(&self) -> LateEvil { log::info("late"); LateEvil { x: self.x } } }
                """,
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            for name, src_code in cases:
                with self.subTest(case=name):
                    p = self.write_case(tmp, f"{name}.sal", src_code)
                    r = self.run_salus("check", str(p))
                    self.assertNotEqual(r.returncode, 0, name)
                    self.assertIn("[E_PHI]", r.stderr, f"{name}: {r.stderr}")
                    self.assertIn("[CL-72]", r.stderr, f"{name}: {r.stderr}")
                    if "nested_phi_map" in name:
                        self.assertIn("Phi.clone", r.stderr, f"{name}: {r.stderr}")

            async_clone = self.write_case(
                tmp,
                "async_clone_reject.sal",
                """
                module async_clone_reject;
                struct AsyncItem { x: i32; async fn clone(&self) -> AsyncItem { AsyncItem { x: self.x } } }
                fn main() {
                    let p = Phi::new(AsyncItem { x: 1 });
                    let _ = p.clone();
                }
                """,
            )
            r_async = self.run_salus("check", str(async_clone))
            self.assertNotEqual(r_async.returncode, 0)
            self.assertIn("[E_TYPE]", r_async.stderr)
            self.assertIn("cannot be `async`", r_async.stderr)

            derive_arr = self.write_case(
                tmp,
                "derive_phi_array_reject.sal",
                """
                module derive_phi_array_reject;
                #[derive(Clone)]
                struct Record {
                    ids: [Phi<i32>; 2];
                }
                fn main() {}
                """,
            )
            r_arr = self.run_salus("check", str(derive_arr))
            self.assertNotEqual(r_arr.returncode, 0)
            self.assertIn("[E_MOVE]", r_arr.stderr)
            self.assertIn("cannot derive `Clone` for non-Copy array field", r_arr.stderr)

            derive_tup = self.write_case(
                tmp,
                "derive_phi_tuple_reject.sal",
                """
                module derive_phi_tuple_reject;
                #[derive(Clone)]
                struct PairRec {
                    pair: (Phi<i32>, i32);
                }
                fn main() {}
                """,
            )
            r_tup = self.run_salus("check", str(derive_tup))
            self.assertNotEqual(r_tup.returncode, 0)
            self.assertIn("[E_MOVE]", r_tup.stderr)
            self.assertIn("cannot derive `Clone` for non-Copy tuple field", r_tup.stderr)

            derive_cell = self.write_case(
                tmp,
                "derive_cell_error_preserved.sal",
                """
                module derive_cell_error_preserved;
                #[derive(Clone)]
                struct Bad {
                    cell: Cell<i32>;
                }
                fn main() {}
                """,
            )
            r_cell = self.run_salus("check", str(derive_cell))
            self.assertNotEqual(r_cell.returncode, 0)
            self.assertIn("[E_MOVE] cannot move 'self.cell': it is only borrowed here", r_cell.stderr)

            priv_dir = tmp / "cross_priv"
            priv_dir.mkdir()
            (priv_dir / "hidden_clone.sal").write_text(
                """
                module hidden_clone;
                export struct SecretWrap {
                    val: i32;
                    fn clone(&self) -> SecretWrap { SecretWrap { val: self.val } }
                }
                export fn make_wrap(v: i32) -> Phi<SecretWrap> {
                    Phi::new(SecretWrap { val: v })
                }
                """,
                encoding="utf-8",
            )
            priv_main = priv_dir / "main.sal"
            priv_main.write_text(
                """
                module main;
                import hidden_clone;
                fn main() {
                    let p = hidden_clone::make_wrap(7);
                    let _ = p.clone();
                }
                """,
                encoding="utf-8",
            )
            r_priv = self.run_salus("check", str(priv_main))
            self.assertNotEqual(r_priv.returncode, 0)
            self.assertIn("[E_MODULE_PRIVATE]", r_priv.stderr)

            # Public concept-impl `.clone()` works across modules while non-exported foreign `.clone()` fails above.
            pub_dir = tmp / "cross_concept_clone"
            pub_dir.mkdir()
            (pub_dir / "clone_iface.sal").write_text(
                """
                module clone_iface;
                export concept Clonable {
                    type Cloned;
                    fn clone(&self) -> Self::Cloned;
                }
                export struct PublicWrap {
                    val: i32;
                }
                impl Clonable for PublicWrap {
                    type Cloned = PublicWrap;
                    fn clone(&self) -> Self::Cloned { PublicWrap { val: self.val } }
                }
                export fn make_pub(v: i32) -> Phi<PublicWrap> {
                    Phi::new(PublicWrap { val: v })
                }
                export fn read_val(w: PublicWrap) -> i32 { w.val }
                """,
                encoding="utf-8",
            )
            pub_main = pub_dir / "main.sal"
            pub_main.write_text(
                """
                module main;
                import clone_iface;
                fn main() {
                    let p = clone_iface::make_pub(9);
                    let q = p.clone();
                    io::println(clone_iface::read_val(p.reveal("pub-a")) + clone_iface::read_val(q.reveal("pub-b")));
                }
                """,
                encoding="utf-8",
            )
            r_pub = self.run_salus("run", str(pub_main))
            self.assertEqual(r_pub.returncode, 0, r_pub.stderr)
            self.assertEqual(r_pub.stdout, "18\n")

    def test_phi_class_c_static_no_alloc(self):
        ok_code = """
        #![safety_class(C)]
        module class_c_ok;

        struct InitBox {
            val: i32;
            #[init]
            fn clone(&self) -> InitBox {
                let tag = String::from("ok");
                InitBox { val: self.val + text::byte_len(&tag) }
            }
        }

        struct ManualOuter {
            inner: InitBox;
            fn clone(&self) -> ManualOuter {
                ManualOuter { inner: InitBox { val: self.inner.val } }
            }
        }

        #[init]
        fn init_phi_alloc() -> i32 {
            let ps: Phi<String> = Phi::new(String::from("hi"));
            let pb: Phi<InitBox> = Phi::new(InitBox { val: 3 });
            let po: Phi<Option<[i32; 65]>> = Phi::new(None);
            let ps2 = ps.clone();
            let pb2 = pb.clone();
            let po2 = po.clone();
            let _ = (ps.reveal("c-i1"), ps2.reveal("c-i2"), pb.reveal("c-i3"), po.reveal("c-i4"), po2.reveal("c-i5"));
            pb2.reveal("c-i6").val
        }

        fn work(
            pi: Phi<i32>,
            ps: Phi<str>,
            pb: Phi<bool>,
            pmg: Phi<f64[mg]>
        ) -> i32 {
            let pi2 = pi.clone();
            let ps2 = ps.clone();
            let pb2 = pb.clone();
            let pmg2 = pmg.clone();
            let mo = Phi::new(ManualOuter { inner: InitBox { val: 4 } });
            let mo2 = mo.clone();
            var small: [Phi<i32>; 4] = [Phi::new(1), Phi::new(2), Phi::new(3), Phi::new(4)];
            small[0] = Phi::new(9);
            let _ = (ps2.reveal("c-ok1"), pb2.reveal("c-ok2"), pmg2.reveal("c-ok3"), pi.reveal("c-ok4"));
            let _ = (small[0].clone().reveal("c-ok5"), small[1].clone().reveal("c-ok6"), small[2].clone().reveal("c-ok7"), small[3].clone().reveal("c-ok8"));
            let _ = (mo.reveal("c-mo1"), mo2.reveal("c-mo2").inner.val);
            pi2.reveal("c-ok9")
        }

        fn main() {
            let a = work(Phi::new(5), Phi::new("S"), Phi::new(true), Phi::new(1.0[mg]));
            let b = init_phi_alloc();
            io::println(a);
            io::println(b);
        }
        """
        reject_cases = [
            (
                "phi_string_clone_outside_init",
                "dynamic allocation",
                """
                #![safety_class(C)]
                module c_str;
                fn bad(p: Phi<String>) { let _ = p.clone(); }
                fn main() {}
                """,
            ),
            (
                "phi_vec_clone_outside_init",
                "dynamic allocation",
                """
                #![safety_class(C)]
                module c_vec;
                fn bad(p: Phi<Vec<i32>>) { let _ = p.clone(); }
                fn main() {}
                """,
            ),
            (
                "phi_arc_clone_outside_init",
                "dynamic allocation",
                """
                #![safety_class(C)]
                module c_arc;
                struct S { x: i32; }
                fn bad(p: Phi<Arc<S>>) { let _ = p.clone(); }
                fn main() {}
                """,
            ),
            (
                "phi_init_clone_outside_init",
                "calling #[init] function",
                """
                #![safety_class(C)]
                module c_init_fn;
                struct InitClone {
                    x: i32;
                    #[init]
                    fn clone(&self) -> InitClone {
                        let s = String::from("tmp");
                        InitClone { x: self.x + text::byte_len(&s) }
                    }
                }
                fn bad(p: Phi<InitClone>) { let _ = p.clone(); }
                fn main() {}
                """,
            ),
            (
                "phi_init_clone_in_main_loop",
                "inside a loop is forbidden",
                """
                #![safety_class(C)]
                module c_init_loop;
                struct InitClone {
                    x: i32;
                    #[init]
                    fn clone(&self) -> InitClone {
                        let s = String::from("tmp");
                        InitClone { x: self.x + text::byte_len(&s) }
                    }
                }
                fn main() {
                    var i: i32 = 0;
                    #[bounded(2)]
                    while i < 2 {
                        let p = Phi::new(InitClone { x: i });
                        let _ = p.clone();
                        i += 1;
                    }
                }
                """,
            ),
            (
                "phi_vec_init_clone_inside_init",
                "inside a loop is forbidden",
                """
                #![safety_class(C)]
                module c_vec_init_loop;
                struct InitClone {
                    x: i32;
                    #[init]
                    fn clone(&self) -> InitClone {
                        let s = String::from("tmp");
                        InitClone { x: self.x + text::byte_len(&s) }
                    }
                }
                #[init]
                fn setup(v: Phi<Vec<InitClone>>) {
                    let _ = v.clone();
                }
                fn main() {}
                """,
            ),
            (
                "phi_option_boxed_array_clone_outside_init",
                "boxed object",
                """
                #![safety_class(C)]
                module c_opt_box;
                fn bad(p: Phi<Option<[i32; 65]>>) { let _ = p.clone(); }
                fn main() {}
                """,
            ),
            (
                "boxed_phi_i32_array_cow_outside_init",
                "array copy-on-write allocation",
                """
                #![safety_class(C)]
                module c_box_i32;
                fn make9(v: i32) -> [Phi<i32>; 9] {
                    [Phi::new(v), Phi::new(v), Phi::new(v), Phi::new(v), Phi::new(v),
                     Phi::new(v), Phi::new(v), Phi::new(v), Phi::new(v)]
                }
                fn bad(grid: [[Phi<i32>; 9]; 8]) {
                    var local = grid;
                    local[0] = make9(9);
                }
                fn main() {}
                """,
            ),
            (
                "boxed_phi_str_array_cow_outside_init",
                "array copy-on-write allocation",
                """
                #![safety_class(C)]
                module c_box_str;
                fn make5() -> [Phi<str>; 5] {
                    [Phi::new("a"), Phi::new("b"), Phi::new("c"), Phi::new("d"), Phi::new("e")]
                }
                fn bad(grid: [[Phi<str>; 5]; 7]) {
                    var local = grid;
                    local[0] = make5();
                }
                fn main() {}
                """,
            ),
        ]
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            self.assert_three_engines(tmp, "class_c_ok.sal", ok_code, "5\n5\n")
            for label, want_msg, bad_src in reject_cases:
                with self.subTest(case=label):
                    p = self.write_case(tmp, f"{label}.sal", bad_src)
                    r = self.run_salus("check", str(p))
                    self.assertNotEqual(r.returncode, 0, label)
                    self.assertIn("[E_PROFILE]", r.stderr, f"{label}: {r.stderr}")
                    self.assertIn(want_msg, r.stderr, f"{label}: {r.stderr}")

    def test_phi_ownership_asan_ubsan(self):
        code = """
        module stage7c_asan;

        #[derive(Clone)]
        struct TagItem {
            label: String;
            code: i32;
        }

        struct DtorName {
            tag: str;
            ~DtorName() { trace::audit(self.tag); }
        }

        fn main() {
            let ps: Phi<String> = Phi::new(String::from("ASAN-STR"));
            let ps2 = ps.clone();
            io::println(f"{ps.reveal("a-s1")}:{ps2.reveal("a-s2")}");

            var nums = Vec::<i32>::new();
            nums.push(7);
            nums.push(8);
            let pv = Phi::<Vec<i32>>::new(nums);
            let pv2 = pv.clone();
            let v1 = pv.reveal("a-v1");
            let v2 = pv2.reveal("a-v2");
            io::println(f"{v1[0]}:{v2[1]}");

            let pt = Phi::new(TagItem { label: String::from("TAG"), code: 3 });
            let pt2 = pt.clone();
            let t1 = pt.reveal("a-t1");
            let t2 = pt2.reveal("a-t2");
            io::println(f"{t1.label}:{t1.code}:{t2.label}:{t2.code}");

            var vp = Vec::<Phi<String>>::new();
            vp.push(Phi::new(String::from("ONE")));
            vp.push(Phi::new(String::from("TWO")));
            let vp2 = vp.clone();
            let popped = vp.pop();
            let pop_val = match popped {
                Some(x) => x.reveal("a-pop"),
                None => String::from("none"),
            };
            io::println(f"{pop_val}:{vp2.len()}:{vp2[0].clone().reveal("a-vp20")}");

            {
                var names: [Phi<DtorName>; 2] = [
                    Phi::new(DtorName { tag: "first" }),
                    Phi::new(DtorName { tag: "second" }),
                ];
                let mn = &mut names[..];
                mn[0] = Phi::new(DtorName { tag: "replaced" });
            }
            io::println("asan-done");
        }
        """
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(tmp, "asan_phi.sal", code)
            mir = self.run_salus("run", "--engine", "mir", str(src))
            self.assertEqual(mir.returncode, 0, mir.stderr)
            out_bin = tmp / "asan_phi_app"
            bld = self.run_salus("build", "--sanitize-native", "-o", str(out_bin), str(src))
            self.assertEqual(bld.returncode, 0, bld.stderr)
            nat = subprocess.run([str(out_bin)], capture_output=True, text=True, env=sanitizer_env(), timeout=60)
            self.assert_no_sanitizer_errors(nat)
            self.assertEqual(nat.returncode, 0, nat.stderr)
            self.assertEqual(nat.stdout, "ASAN-STR:ASAN-STR\n7:8\nTAG:3:TAG:3\nTWO:2:ONE\nasan-done\n")
            self.assertEqual(mir.stdout, nat.stdout)
            mir_audits = [ln for ln in mir.stderr.splitlines() if ln.startswith("audit:")]
            nat_audits = [ln for ln in nat.stderr.splitlines() if ln.startswith("audit:")]
            self.assertEqual(mir_audits, nat_audits)
            self.assertEqual(nat_audits[-3:], ["audit:first", "audit:second", "audit:replaced"])

    def test_phi_repl_own_and_native_guard(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td)
            src = self.write_case(
                tmp,
                "repl_phi.sal",
                """
                module repl_phi;
                struct Pair { x: i32; }
                struct ImpureBox<T> {
                    val: T;
                    fn clone(&self) -> ImpureBox<T> {
                        io::println("impure-generic-clone");
                        ImpureBox::<T> { val: self.val.clone() }
                    }
                }
                export fn make_impure_phi(v: i32) -> Phi<ImpureBox<i32>> {
                    Phi::new(ImpureBox::<i32> { val: v })
                }
                fn main() {}
                """,
            )
            ast_cmds = (
                'let s = Phi::new("SYN");\n'
                ":own s\n"
                "let s2 = s.clone();\n"
                ":own s\n"
                ":own s2\n"
                "let s3 = s;\n"
                ":own s\n"
                "let n: Phi<i32> = Phi::new(7);\n"
                ":own n\n"
                "let n2 = n;\n"
                ":own n\n"
                "let imp = make_impure_phi(1);\n"
                "let _ = imp.clone();\n"
                ":quit\n"
            )
            r_ast = self.run_salus("repl", str(src), input_data=ast_cmds)
            self.assertEqual(r_ast.returncode, 0, r_ast.stderr)
            self.assertEqual(
                r_ast.stdout.splitlines(),
                [
                    "s : Phi<str>",
                    "s : Phi<str> (owned)",
                    "s2 : Phi<str>",
                    "s : Phi<str> (owned)",
                    "s2 : Phi<str> (owned)",
                    "s3 : Phi<str>",
                    "s : Phi<str> (moved)",
                    "n : Phi<i32>",
                    "n : Phi<i32> (owned)",
                    "n2 : Phi<i32>",
                    "n : Phi<i32> (moved)",
                    "imp : Phi<ImpureBox<i32>>",
                ],
            )
            self.assertIn("[E_PHI] protected data cannot be used here", r_ast.stderr)

            nat_cmds = (
                'let s = Phi::new("SYN");\n'
                "let s2 = s.clone();\n"
                "let bad = Phi::new(Pair { x: 1 });\n"
                "make_impure_phi(1).clone()\n"
                ":quit\n"
            )
            r_nat = self.run_salus("repl", "--engine", "native", str(src), input_data=nat_cmds)
            self.assertEqual(r_nat.returncode, 0, r_nat.stderr)
            self.assertIn("s : Phi<str>\ns2 : Phi<str>\n", r_nat.stdout)
            self.assertIn("[E_TYPE]", r_nat.stderr)
            self.assertIn("[E_PHI] protected data cannot be used here", r_nat.stderr)

            src_warm = self.write_case(
                tmp,
                "repl_warm.sal",
                """
                module repl_warm;
                struct WarmBox<T> {
                    val: T;
                    fn clone(&self) -> WarmBox<T> {
                        io::println("warm-impure-clone");
                        WarmBox::<T> { val: self.val.clone() }
                    }
                }
                fn clone_warm_box() -> Result<_> {
                    let b = WarmBox::<i32> { val: 1 };
                    let _ = b.clone();
                    Result::Ok(1)
                }
                export fn make_phi(v: i32) -> Phi<WarmBox<i32>> { Phi::new(WarmBox::<i32> { val: v }) }
                fn main() {}
                """,
            )
            warm_cmds = "make_phi(1).clone()\n:quit\n"
            r_warm_ast = self.run_salus("repl", str(src_warm), input_data=warm_cmds)
            self.assertEqual(r_warm_ast.returncode, 0, r_warm_ast.stderr)
            self.assertIn("[E_PHI] protected data cannot be used here", r_warm_ast.stderr)
            r_warm_nat = self.run_salus("repl", "--engine", "native", str(src_warm), input_data=warm_cmds)
            self.assertEqual(r_warm_nat.returncode, 0, r_warm_nat.stderr)
            self.assertIn("[E_PHI] protected data cannot be used here", r_warm_nat.stderr)

    def test_lsp_phi_and_patient_id_completions(self):
        with tempfile.TemporaryDirectory() as td:
            tmp = Path(td).resolve()
            path = tmp / "lsp_phi.sal"
            src = (
                "module lsp_phi;\n"
                "fn sneak() { io::println(\"x\"); }\n"
                "struct NonClone { x: i32; }\n"
                "struct Evil { x: i32; fn clone(&self) -> Evil { io::println(\"x\"); Evil { x: self.x } } }\n"
                "struct EvilTrans { x: i32; fn clone(&self) -> EvilTrans { sneak(); EvilTrans { x: self.x } } }\n"
                "struct BadRet { x: i32; fn clone(&self) -> i32 { self.x } }\n"
                "struct BadGeneric<T> { val: T; fn clone(&self) -> BadGeneric<i32> { BadGeneric::<i32> { val: 1 } } }\n"
                "struct PureReplace {\n"
                "    x: i32;\n"
                "    fn replace(&self, n: i32) -> i32 { n }\n"
                "    fn clone(&self) -> PureReplace { PureReplace { x: self.replace(self.x) } }\n"
                "}\n"
                "concept AssocClone {\n"
                "    type Cloned;\n"
                "    fn clone(&self) -> Self::Cloned;\n"
                "}\n"
                "struct GoodAssoc { x: i32; }\n"
                "impl AssocClone for GoodAssoc {\n"
                "    type Cloned = GoodAssoc;\n"
                "    fn clone(&self) -> Self::Cloned { GoodAssoc { x: self.x } }\n"
                "}\n"
                "struct BadAssoc { x: i32; }\n"
                "impl AssocClone for BadAssoc {\n"
                "    type Cloned = i32;\n"
                "    fn clone(&self) -> Self::Cloned { self.x }\n"
                "}\n"
                "struct PairPartial<A, B> {\n"
                "    a: A;\n"
                "    b: B;\n"
                "    fn clone(&self) -> PairPartial<A, i32> { PairPartial::<A, i32> { a: self.a, b: 1 } }\n"
                "}\n"
                "fn leaf() { io::println(\"mod-leaf\"); }\n"
                "fn call_mod_leaf() { leaf(); }\n"
                "struct LocalShadow {\n"
                "    x: i32;\n"
                "    fn clone(&self) -> LocalShadow {\n"
                "        fn leaf() {}\n"
                "        leaf();\n"
                "        call_mod_leaf();\n"
                "        LocalShadow { x: self.x }\n"
                "    }\n"
                "}\n"
                "struct Slot<T> { value: T; }\n"
                "struct InnerImpure {\n"
                "    x: i32;\n"
                "    fn poke(&self) { io::println(\"inner\"); }\n"
                "}\n"
                "struct FieldImpure {\n"
                "    inner: InnerImpure;\n"
                "    fn clone(&self) -> FieldImpure {\n"
                "        self.inner.poke();\n"
                "        FieldImpure { inner: InnerImpure { x: self.inner.x } }\n"
                "    }\n"
                "}\n"
                "struct FieldGenImpure {\n"
                "    slot: Slot<InnerImpure>;\n"
                "    fn clone(&self) -> FieldGenImpure {\n"
                "        self.slot.value.poke();\n"
                "        FieldGenImpure { slot: Slot::<InnerImpure> { value: InnerImpure { x: self.slot.value.x } } }\n"
                "    }\n"
                "}\n"
                "struct InnerPure {\n"
                "    x: i32;\n"
                "    fn poke(&self) {}\n"
                "}\n"
                "struct WrapperGen<T> {\n"
                "    slot: Slot<T>;\n"
                "    fn clone(&self) -> WrapperGen<T> {\n"
                "        self.slot.value.poke();\n"
                "        WrapperGen::<T> { slot: Slot::<T> { value: self.slot.value } }\n"
                "    }\n"
                "}\n"
                "struct FieldGenOuter<T> {\n"
                "    slot: Slot<InnerImpure>;\n"
                "    val: T;\n"
                "    fn clone(&self) -> FieldGenOuter<T> {\n"
                "        self.slot.value.poke();\n"
                "        FieldGenOuter::<T> { slot: Slot::<InnerImpure> { value: InnerImpure { x: self.slot.value.x } }, val: self.val }\n"
                "    }\n"
                "}\n"
                "struct SlotHelper<T> {\n"
                "    value: T;\n"
                "    fn touch(&self) { self.value.poke(); }\n"
                "}\n"
                "struct SharedWalkImpure {\n"
                "    good: SlotHelper<InnerPure>;\n"
                "    bad: SlotHelper<InnerImpure>;\n"
                "    fn clone(&self) -> SharedWalkImpure {\n"
                "        self.good.touch();\n"
                "        self.bad.touch();\n"
                "        SharedWalkImpure {\n"
                "            good: SlotHelper::<InnerPure> { value: InnerPure { x: self.good.value.x } },\n"
                "            bad: SlotHelper::<InnerImpure> { value: InnerImpure { x: self.bad.value.x } }\n"
                "        }\n"
                "    }\n"
                "}\n"
                "struct SharedWalkPure {\n"
                "    a: SlotHelper<InnerPure>;\n"
                "    b: SlotHelper<InnerPure>;\n"
                "    fn clone(&self) -> SharedWalkPure {\n"
                "        self.a.touch();\n"
                "        self.b.touch();\n"
                "        SharedWalkPure {\n"
                "            a: SlotHelper::<InnerPure> { value: InnerPure { x: self.a.value.x } },\n"
                "            b: SlotHelper::<InnerPure> { value: InnerPure { x: self.b.value.x } }\n"
                "        }\n"
                "    }\n"
                "}\n"
                "struct WrapBox<T> { val: T; }\n"
                "impl<T> AssocClone for WrapBox<(T, i32)> {\n"
                "    type Cloned = WrapBox<(T, i32)>;\n"
                "    fn clone(&self) -> Self::Cloned { WrapBox::<(T, i32)> { val: (self.val.0, self.val.1) } }\n"
                "}\n"
                "struct ScopeLeak {\n"
                "    x: i32;\n"
                "    fn clone(&self) -> ScopeLeak {\n"
                "        if false { let c: PureReplace = PureReplace { x: 1 }; let _ = c.replace(2); }\n"
                "        else { let c = Cell::new(1); let _ = c.replace(2); }\n"
                "        ScopeLeak { x: self.x }\n"
                "    }\n"
                "}\n"
                "struct Record { x: i32; fn clone(&self) -> Record { Record { x: self.x } } }\n"
                "fn check_phi(\n"
                "    p_str: Phi<str>,\n"
                "    p_int: Phi<i32>,\n"
                "    bphi: &Phi<str>,\n"
                "    pid: PatientId,\n"
                "    bpid: &PatientId,\n"
                "    arr: [Phi<i32>; 2],\n"
                "    sl: &[Phi<i32>],\n"
                "    nested_arr: [[Phi<i32>; 2]; 2],\n"
                "    nested_copy_arr: [[i32; 2]; 2],\n"
                "    nested_sl: &[[PatientId; 2]],\n"
                "    rec_sl: &[Record],\n"
                "    copy_sl: &[i32],\n"
                "    p_nc: Phi<NonClone>,\n"
                "    bp_nc: &Phi<NonClone>,\n"
                "    v_nc: Vec<Phi<NonClone>>,\n"
                "    v_ok: Vec<Phi<i32>>,\n"
                "    o_nc: Option<Phi<NonClone>>,\n"
                "    o_ok: Option<Phi<i32>>,\n"
                "    p_evil: Phi<Evil>,\n"
                "    p_evil_trans: Phi<EvilTrans>,\n"
                "    p_badret: Phi<BadRet>,\n"
                "    p_badgen: Phi<BadGeneric<bool>>,\n"
                "    p_pure_replace: Phi<PureReplace>,\n"
                "    p_good_assoc: Phi<GoodAssoc>,\n"
                "    p_bad_assoc: Phi<BadAssoc>,\n"
                "    p_pair_ok: Phi<PairPartial<bool, i32>>,\n"
                "    p_pair_bad: Phi<PairPartial<bool, bool>>,\n"
                "    p_field_impure: Phi<FieldImpure>,\n"
                "    p_field_gen: Phi<FieldGenImpure>,\n"
                "    p_wrapper_gen_impure: Phi<WrapperGen<InnerImpure>>,\n"
                "    p_wrapper_gen_pure: Phi<WrapperGen<InnerPure>>,\n"
                "    p_field_gen_outer: Phi<FieldGenOuter<i32>>,\n"
                "    p_shared_walk_impure: Phi<SharedWalkImpure>,\n"
                "    p_shared_walk_pure: Phi<SharedWalkPure>,\n"
                "    p_wrap_tup_ok: Phi<WrapBox<(bool, i32)>>,\n"
                "    p_wrap_tup_bad: Phi<WrapBox<(bool, bool)>>,\n"
                "    p_local_shadow: Phi<LocalShadow>,\n"
                "    p_scope_leak: Phi<ScopeLeak>,\n"
                "    tup_arr: [(i32, i32); 2]\n"
                ") {\n"
                "    p_str.\n"
                "    p_int.\n"
                "    bphi.\n"
                "    pid.\n"
                "    bpid.\n"
                "    arr.\n"
                "    sl.\n"
                "    nested_arr.\n"
                "    nested_copy_arr.\n"
                "    nested_sl.\n"
                "    rec_sl.\n"
                "    copy_sl.\n"
                "    p_nc.\n"
                "    bp_nc.\n"
                "    v_nc.\n"
                "    v_ok.\n"
                "    o_nc.\n"
                "    o_ok.\n"
                "    p_evil.\n"
                "    p_evil_trans.\n"
                "    p_badret.\n"
                "    p_badgen.\n"
                "    p_pure_replace.\n"
                "    p_good_assoc.\n"
                "    p_bad_assoc.\n"
                "    p_pair_ok.\n"
                "    p_pair_bad.\n"
                "    p_field_impure.\n"
                "    p_field_gen.\n"
                "    p_wrapper_gen_impure.\n"
                "    p_wrapper_gen_pure.\n"
                "    p_field_gen_outer.\n"
                "    p_shared_walk_impure.\n"
                "    p_shared_walk_pure.\n"
                "    p_wrap_tup_ok.\n"
                "    p_wrap_tup_bad.\n"
                "    p_local_shadow.\n"
                "    p_scope_leak.\n"
                "    tup_arr.\n"
                "}\n"
            )
            src_lines = src.splitlines()
            dot_order = [
                "p_str.",
                "p_int.",
                "bphi.",
                "pid.",
                "bpid.",
                "arr.",
                "sl.",
                "nested_arr.",
                "nested_copy_arr.",
                "nested_sl.",
                "rec_sl.",
                "copy_sl.",
                "p_nc.",
                "bp_nc.",
                "v_nc.",
                "v_ok.",
                "o_nc.",
                "o_ok.",
                "p_evil.",
                "p_evil_trans.",
                "p_badret.",
                "p_badgen.",
                "p_pure_replace.",
                "p_good_assoc.",
                "p_bad_assoc.",
                "p_pair_ok.",
                "p_pair_bad.",
                "p_field_impure.",
                "p_field_gen.",
                "p_wrapper_gen_impure.",
                "p_wrapper_gen_pure.",
                "p_field_gen_outer.",
                "p_shared_walk_impure.",
                "p_shared_walk_pure.",
                "p_wrap_tup_ok.",
                "p_wrap_tup_bad.",
                "p_local_shadow.",
                "p_scope_leak.",
                "tup_arr.",
            ]
            dot_set = set(dot_order)
            pos_by_tok = {
                line.strip(): {"line": idx, "character": len(line)}
                for idx, line in enumerate(src_lines)
                if line.strip() in dot_set
            }
            path.write_text(src, encoding="utf-8")
            uri = path.as_uri()
            reqs = [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": tmp.as_uri(), "capabilities": {}}},
                {
                    "jsonrpc": "2.0",
                    "method": "textDocument/didOpen",
                    "params": {"textDocument": {"uri": uri, "languageId": "salus", "version": 1, "text": src}},
                },
            ]
            for req_id, tok in enumerate(dot_order, start=2):
                reqs.append(
                    {
                        "jsonrpc": "2.0",
                        "id": req_id,
                        "method": "textDocument/completion",
                        "params": {"textDocument": {"uri": uri}, "position": pos_by_tok[tok]},
                    }
                )
            reqs.extend(
                [
                    {"jsonrpc": "2.0", "id": 50, "method": "shutdown", "params": None},
                    {"jsonrpc": "2.0", "method": "exit", "params": None},
                ]
            )
            res = self.run_salus("lsp", input_data=b"".join(_lsp_frame(m) for m in reqs))
            self.assertEqual(res.returncode, 0, res.stderr.decode("utf-8", errors="replace"))
            by_id = {m["id"]: m["result"] for m in _read_lsp_messages(res.stdout) if "id" in m}

            def labels_of(result):
                items = result["items"] if isinstance(result, dict) else result
                return {item["label"] for item in items}

            by_tok = {tok: labels_of(by_id[idx]) for idx, tok in enumerate(dot_order, start=2)}
            self.assertEqual(by_tok["p_str."], {"clone", "map", "reveal"})
            self.assertEqual(by_tok["p_int."], {"clone", "map", "reveal"})
            self.assertEqual(by_tok["bphi."], {"clone"})
            self.assertIn("clone", by_tok["pid."])
            self.assertIn("clone", by_tok["bpid."])
            self.assertEqual(by_tok["arr."], {"len"})
            self.assertEqual(by_tok["sl."], {"len", "is_empty"})
            self.assertEqual(by_tok["nested_arr."], {"len"})
            self.assertEqual(by_tok["nested_copy_arr."], {"len", "clone"})
            self.assertEqual(by_tok["nested_sl."], {"len", "is_empty"})
            self.assertEqual(by_tok["rec_sl."], {"len", "is_empty"})
            self.assertEqual(by_tok["copy_sl."], {"len", "is_empty", "get", "first", "last"})
            self.assertEqual(by_tok["p_nc."], {"map", "reveal"})
            self.assertEqual(by_tok["bp_nc."], set())
            self.assertNotIn("clone", by_tok["v_nc."])
            self.assertIn("len", by_tok["v_nc."])
            self.assertIn("clone", by_tok["v_ok."])
            self.assertIn("len", by_tok["v_ok."])
            self.assertNotIn("clone", by_tok["o_nc."])
            self.assertIn("is_some", by_tok["o_nc."])
            self.assertIn("clone", by_tok["o_ok."])
            self.assertIn("is_some", by_tok["o_ok."])
            self.assertEqual(by_tok["p_evil."], {"map", "reveal"})
            self.assertEqual(by_tok["p_evil_trans."], {"map", "reveal"})
            self.assertEqual(by_tok["p_badret."], {"map", "reveal"})
            self.assertEqual(by_tok["p_badgen."], {"map", "reveal"})
            self.assertEqual(by_tok["p_pure_replace."], {"clone", "map", "reveal"})
            self.assertEqual(by_tok["p_good_assoc."], {"clone", "map", "reveal"})
            self.assertEqual(by_tok["p_bad_assoc."], {"map", "reveal"})
            self.assertEqual(by_tok["p_pair_ok."], {"clone", "map", "reveal"})
            self.assertEqual(by_tok["p_pair_bad."], {"map", "reveal"})
            self.assertEqual(by_tok["p_field_impure."], {"map", "reveal"})
            self.assertEqual(by_tok["p_field_gen."], {"map", "reveal"})
            self.assertEqual(by_tok["p_wrapper_gen_impure."], {"map", "reveal"})
            self.assertEqual(by_tok["p_wrapper_gen_pure."], {"clone", "map", "reveal"})
            self.assertEqual(by_tok["p_field_gen_outer."], {"map", "reveal"})
            self.assertEqual(by_tok["p_shared_walk_impure."], {"map", "reveal"})
            self.assertEqual(by_tok["p_shared_walk_pure."], {"clone", "map", "reveal"})
            self.assertEqual(by_tok["p_wrap_tup_ok."], {"clone", "map", "reveal"})
            self.assertEqual(by_tok["p_wrap_tup_bad."], {"map", "reveal"})
            self.assertEqual(by_tok["p_local_shadow."], {"map", "reveal"})
            self.assertEqual(by_tok["p_scope_leak."], {"map", "reveal"})
            self.assertEqual(by_tok["tup_arr."], {"len"})

            (tmp / "hidden_clone.sal").write_text(
                """
                module hidden_clone;
                export struct SecretWrap {
                    val: i32;
                    fn clone(&self) -> SecretWrap { SecretWrap { val: self.val } }
                }
                export fn make_wrap(v: i32) -> Phi<SecretWrap> {
                    Phi::new(SecretWrap { val: v })
                }
                """,
                encoding="utf-8",
            )
            (tmp / "clone_iface.sal").write_text(
                """
                module clone_iface;
                export concept Clonable {
                    type Cloned;
                    fn clone(&self) -> Self::Cloned;
                }
                export struct PublicWrap {
                    val: i32;
                }
                impl Clonable for PublicWrap {
                    type Cloned = PublicWrap;
                    fn clone(&self) -> Self::Cloned { PublicWrap { val: self.val } }
                }
                export fn make_pub(v: i32) -> Phi<PublicWrap> {
                    Phi::new(PublicWrap { val: v })
                }
                """,
                encoding="utf-8",
            )

            (tmp / "clean_mod.sal").write_text(
                """
                module clean_mod;
                export fn helper() -> i32 { 1 }
                """,
                encoding="utf-8",
            )
            (tmp / "dirty_mod.sal").write_text(
                """
                module dirty_mod;
                export fn helper() -> i32 { io::println("d"); 1 }
                """,
                encoding="utf-8",
            )
            (tmp / "clean_inner.sal").write_text(
                """
                module clean_inner;
                export struct Inner {
                    x: i32;
                    export fn make() -> Inner { Inner { x: 1 } }
                    export fn dup(&self) -> Inner { Inner { x: self.x } }
                    export fn poke(&self) {}
                }
                """,
                encoding="utf-8",
            )
            (tmp / "dirty_inner.sal").write_text(
                """
                module dirty_inner;
                export struct Inner {
                    x: i32;
                    export fn make() -> Inner { Inner { x: 1 } }
                    export fn poke(&self) { io::println("dirty"); }
                }
                """,
                encoding="utf-8",
            )

            sem_cases = [
                ("sem_inferred_arr.sal", "module sem_inferred_arr;\nfn f() {\n    let arr = [Phi::new(1), Phi::new(2)];\n    arr.\n}\n", 3, 8, {"len"}, set()),
                ("sem_nested_arr.sal", "module sem_nested_arr;\nfn f(na: [[Phi<i32>; 2]; 2]) {\n    na.\n}\n", 2, 7, {"len"}, set()),
                ("sem_nested_copy.sal", "module sem_nested_copy;\nfn f(nca: [[i32; 2]; 2]) {\n    nca.\n}\n", 2, 8, {"len", "clone"}, set()),
                ("sem_nested_pid_sl.sal", "module sem_nested_pid_sl;\nfn f(ns: &[[PatientId; 2]]) {\n    ns.\n}\n", 2, 7, {"len", "is_empty"}, set()),
                ("sem_rec_sl.sal", "module sem_rec_sl;\nstruct Record { x: i32; }\nfn f(rsl: &[Record]) {\n    rsl.\n}\n", 3, 8, {"len", "is_empty"}, set()),
                ("sem_copy_sl.sal", "module sem_copy_sl;\nfn f(csl: &[i32]) {\n    csl.\n}\n", 2, 8, {"len", "is_empty", "get", "first", "last"}, set()),
                ("sem_pnc.sal", "module sem_pnc;\nstruct NonClone { x: i32; }\nfn f() {\n    let p_nc = Phi::new(NonClone { x: 1 });\n    p_nc.\n}\n", 4, 9, {"map", "reveal"}, set()),
                ("sem_bpnc.sal", "module sem_bpnc;\nstruct NonClone { x: i32; }\nfn f(bp: &Phi<NonClone>) {\n    bp.\n}\n", 3, 7, set(), set()),
                ("sem_pevil.sal", "module sem_pevil;\nfn sneak() { io::println(\"x\"); }\nstruct Evil { x: i32; fn clone(&self) -> Evil { sneak(); Evil { x: self.x } } }\nfn f() {\n    let p = Phi::new(Evil { x: 1 });\n    p.\n}\n", 5, 6, {"map", "reveal"}, set()),
                ("sem_pbadret.sal", "module sem_pbadret;\nstruct BadRet { x: i32; fn clone(&self) -> i32 { self.x } }\nfn f() {\n    let p = Phi::new(BadRet { x: 1 });\n    p.\n}\n", 4, 6, {"map", "reveal"}, set()),
                ("sem_vec_nc.sal", "module sem_vec_nc;\nstruct NonClone { x: i32; }\nfn f() {\n    var v = Vec::<Phi<NonClone>>::new();\n    v.\n}\n", 4, 6, None, {"len", "push"}),
                ("sem_opt_nc.sal", "module sem_opt_nc;\nstruct NonClone { x: i32; }\nfn f() {\n    let o: Option<Phi<NonClone>> = None;\n    o.\n}\n", 4, 6, None, {"is_some"}),
                ("sem_tup_arr.sal", "module sem_tup_arr;\nfn f() {\n    let tup_arr = [(1, 2), (3, 4)];\n    tup_arr.\n}\n", 3, 12, {"len"}, set()),
                ("sem_cloned.sal", "module sem_cloned;\n#[derive(Clone)]\nstruct CloneRec { x: i32; }\nfn f(p: Phi<CloneRec>) {\n    p.\n}\n", 4, 6, {"clone", "map", "reveal"}, set()),
                ("sem_cross_priv.sal", "module sem_cross_priv;\nimport hidden_clone;\nfn f() {\n    let p = hidden_clone::make_wrap(7);\n    p.\n}\n", 4, 6, {"map", "reveal"}, set()),
                ("sem_cross_pub.sal", "module sem_cross_pub;\nimport clone_iface;\nfn f() {\n    let p = clone_iface::make_pub(9);\n    p.\n}\n", 4, 6, {"clone", "map", "reveal"}, set()),
                ("sem_vec_ok.sal", "module sem_vec_ok;\nfn f() {\n    var v = Vec::<Phi<i32>>::new();\n    v.\n}\n", 3, 6, None, {"clone", "len", "push"}),
                ("sem_opt_ok.sal", "module sem_opt_ok;\nfn f() {\n    let o: Option<Phi<i32>> = None;\n    o.\n}\n", 3, 6, None, {"clone", "is_some"}),
                ("sem_badgen.sal", "module sem_badgen;\nstruct BadGeneric<T> {\n    val: T;\n    fn clone(&self) -> BadGeneric<i32> { BadGeneric::<i32> { val: 1 } }\n}\nfn f(p: Phi<BadGeneric<bool>>) {\n    p.\n}\n", 6, 6, {"map", "reveal"}, set()),
                ("sem_badgen_spec.sal", "module sem_badgen_spec;\nstruct BadGeneric<T> {\n    val: T;\n    fn clone(&self) -> BadGeneric<i32> { BadGeneric::<i32> { val: 1 } }\n}\nfn warm() -> BadGeneric<i32> {\n    let b = BadGeneric::<i32> { val: 1 };\n    b.clone()\n}\nfn f() {\n    let p = Phi::new(BadGeneric::<bool> { val: true });\n    p.\n}\n", 11, 6, {"map", "reveal"}, set()),
                ("sem_impure_gen.sal", "module sem_impure_gen;\nfn sneak() { io::println(\"x\"); }\nstruct ImpureGen<T> {\n    val: T;\n    fn clone(&self) -> ImpureGen<T> { sneak(); ImpureGen::<T> { val: self.val } }\n}\nfn f() {\n    let p = Phi::new(ImpureGen::<i32> { val: 1 });\n    p.\n}\n", 8, 6, {"map", "reveal"}, set()),
                ("sem_evil_trans.sal", "module sem_evil_trans;\nfn sneak() { io::println(\"x\"); }\nstruct EvilTrans {\n    x: i32;\n    fn clone(&self) -> EvilTrans { sneak(); EvilTrans { x: self.x } }\n}\nfn f() {\n    let p = Phi::new(EvilTrans { x: 1 });\n    p.\n}\n", 8, 6, {"map", "reveal"}, set()),
                ("sem_pure_replace.sal", "module sem_pure_replace;\nstruct PureReplace {\n    x: i32;\n    fn replace(&self, n: i32) -> i32 { n }\n    fn clone(&self) -> PureReplace { PureReplace { x: self.replace(self.x) } }\n}\nfn f() {\n    let p = Phi::new(PureReplace { x: 7 });\n    p.\n}\n", 8, 6, {"clone", "map", "reveal"}, set()),
                ("sem_wrong_assoc_impl.sal", "module sem_wrong_assoc_impl;\nconcept Clonable {\n    type Cloned;\n    fn clone(&self) -> Self::Cloned;\n}\nstruct WrongAssoc { val: i32; }\nimpl Clonable for WrongAssoc {\n    type Cloned = i32;\n    fn clone(&self) -> Self::Cloned { self.val }\n}\nfn f(p: Phi<WrongAssoc>) {\n    p.\n}\n", 11, 6, {"map", "reveal"}, set()),
                ("sem_badgen_warm_bool.sal", "module sem_badgen_warm_bool;\nstruct BadGeneric<T> {\n    val: T;\n    fn clone(&self) -> BadGeneric<i32> { BadGeneric::<i32> { val: 1 } }\n}\nfn warm() -> BadGeneric<i32> {\n    let b = BadGeneric::<bool> { val: true };\n    b.clone()\n}\nfn f(p: Phi<BadGeneric<bool>>) {\n    p.\n}\n", 10, 6, {"map", "reveal"}, set()),
                ("sem_pair_partial_ok.sal", "module sem_pair_partial_ok;\nstruct PairPartial<A, B> {\n    a: A;\n    b: B;\n    fn clone(&self) -> PairPartial<A, i32> { PairPartial::<A, i32> { a: self.a, b: 1 } }\n}\nfn f(p: Phi<PairPartial<bool, i32>>) {\n    p.\n}\n", 7, 6, {"clone", "map", "reveal"}, set()),
                ("sem_pair_partial_bad.sal", "module sem_pair_partial_bad;\nstruct PairPartial<A, B> {\n    a: A;\n    b: B;\n    fn clone(&self) -> PairPartial<A, i32> { PairPartial::<A, i32> { a: self.a, b: 1 } }\n}\nfn f(p: Phi<PairPartial<bool, bool>>) {\n    p.\n}\n", 7, 6, {"map", "reveal"}, set()),
                ("sem_mod_qual_clean.sal", "module sem_mod_qual_clean;\nimport clean_mod;\nimport dirty_mod;\nstruct CleanGen<T> {\n    val: T;\n    fn clone(&self) -> CleanGen<T> {\n        let _ = clean_mod::helper();\n        CleanGen::<T> { val: self.val }\n    }\n}\nfn f() {\n    let p = Phi::new(CleanGen::<i32> { val: dirty_mod::helper() });\n    p.\n}\n", 12, 6, {"clone", "map", "reveal"}, set()),
                ("sem_mod_qual_dirty.sal", "module sem_mod_qual_dirty;\nimport dirty_mod;\nstruct ImpureQualGen<T> {\n    val: T;\n    fn clone(&self) -> ImpureQualGen<T> {\n        let _ = dirty_mod::helper();\n        ImpureQualGen::<T> { val: self.val }\n    }\n}\nfn f(p: Phi<ImpureQualGen<i32>>) {\n    p.\n}\n", 10, 6, {"map", "reveal"}, set()),
                ("sem_mod_select_dirty.sal", "module sem_mod_select_dirty;\nimport dirty_mod.{helper};\nstruct ImpureSelGen<T> {\n    val: T;\n    fn clone(&self) -> ImpureSelGen<T> {\n        let _ = helper();\n        ImpureSelGen::<T> { val: self.val }\n    }\n}\nfn f(p: Phi<ImpureSelGen<i32>>) {\n    p.\n}\n", 10, 6, {"map", "reveal"}, set()),
                ("sem_pair_fail_bad.sal", "module sem_pair_fail_bad;\nstruct NonClone { x: i32; }\nstruct PairFail<A, B> {\n    a: A;\n    b: B;\n    fn clone(&self) -> PairFail<A, B> { PairFail::<A, B> { a: self.a, b: self.b } }\n}\nfn warm_ok(ok: PairFail<i32, i32>) -> i32 { ok.a }\nfn f(p: Phi<PairFail<i32, NonClone>>) {\n    p.\n}\n", 9, 6, {"map", "reveal"}, set()),
                ("sem_pair_fail_ok.sal", "module sem_pair_fail_ok;\nstruct NonClone { x: i32; }\nstruct PairFail<A, B> {\n    a: A;\n    b: B;\n    fn clone(&self) -> PairFail<A, B> { PairFail::<A, B> { a: self.a, b: self.b } }\n}\nfn warm_bad(bad: PairFail<i32, NonClone>) -> i32 { bad.a }\nfn f(p: Phi<PairFail<i32, i32>>) {\n    p.\n}\n", 9, 6, {"clone", "map", "reveal"}, set()),
                ("sem_mod_inner_collision.sal", "module sem_mod_inner_collision;\nimport clean_inner;\nimport dirty_inner;\nstruct CleanFieldGen<T> {\n    inner: clean_inner::Inner;\n    val: T;\n    fn clone(&self) -> CleanFieldGen<T> {\n        self.inner.poke();\n        CleanFieldGen::<T> { inner: self.inner.dup(), val: self.val }\n    }\n}\nfn use_dirty(d: dirty_inner::Inner) { d.poke(); }\nfn f(p: Phi<CleanFieldGen<i32>>) {\n    p.\n}\n", 13, 6, {"clone", "map", "reveal"}, set()),
                ("sem_field_gen_impure.sal", "module sem_field_gen_impure;\nstruct Slot<T> { value: T; }\nstruct InnerImpure {\n    x: i32;\n    fn poke(&self) { io::println(\"p\"); }\n}\nstruct FieldGenImpure<T> {\n    slot: Slot<InnerImpure>;\n    val: T;\n    fn clone(&self) -> FieldGenImpure<T> {\n        self.slot.value.poke();\n        FieldGenImpure::<T> { slot: Slot::<InnerImpure> { value: InnerImpure { x: self.slot.value.x } }, val: self.val }\n    }\n}\nfn f(p: Phi<FieldGenImpure<i32>>) {\n    p.\n}\n", 15, 6, {"map", "reveal"}, set()),
                ("sem_assoc_fail_sibling_ok.sal", "module sem_assoc_fail_sibling_ok;\nconcept AssocWrapC {\n    type Cloned;\n    type Aux;\n    fn clone(&self) -> Self::Cloned;\n}\nstruct AssocWrap<T> { val: T; }\nimpl<T> AssocWrapC for AssocWrap<T> {\n    type Cloned = AssocWrap<T>;\n    type Aux = Cell<T>;\n    fn clone(&self) -> Self::Cloned { AssocWrap::<T> { val: self.val } }\n}\nfn hold_bad(bad: AssocWrap<Phi<i32>>) { let _ = bad.clone(); }\nfn f(p: Phi<AssocWrap<i32>>) {\n    p.\n}\n", 14, 6, {"clone", "map", "reveal"}, set()),
                ("sem_assoc_fail_sibling_bad.sal", "module sem_assoc_fail_sibling_bad;\nconcept AssocWrapC {\n    type Cloned;\n    type Aux;\n    fn clone(&self) -> Self::Cloned;\n}\nstruct AssocWrap<T> { val: T; }\nimpl<T> AssocWrapC for AssocWrap<T> {\n    type Cloned = AssocWrap<T>;\n    type Aux = Cell<T>;\n    fn clone(&self) -> Self::Cloned { AssocWrap::<T> { val: self.val } }\n}\nfn hold_ok(ok: AssocWrap<i32>) { let _ = ok.clone(); }\nfn f(p: Phi<AssocWrap<Phi<i32>>>) {\n    p.\n}\n", 14, 6, {"map", "reveal"}, set()),
                ("sem_wrap_tup_ok.sal", "module sem_wrap_tup_ok;\nconcept AssocClone {\n    type Cloned;\n    fn clone(&self) -> Self::Cloned;\n}\nstruct WrapBox<T> { val: T; }\nimpl<T> AssocClone for WrapBox<(T, i32)> {\n    type Cloned = WrapBox<(T, i32)>;\n    fn clone(&self) -> Self::Cloned { WrapBox::<(T, i32)> { val: (self.val.0, self.val.1) } }\n}\nfn f(p: Phi<WrapBox<(bool, i32)>>) {\n    p.\n}\n", 11, 6, {"clone", "map", "reveal"}, set()),
                ("sem_wrap_tup_bad.sal", "module sem_wrap_tup_bad;\nconcept AssocClone {\n    type Cloned;\n    fn clone(&self) -> Self::Cloned;\n}\nstruct WrapBox<T> { val: T; }\nimpl<T> AssocClone for WrapBox<(T, i32)> {\n    type Cloned = WrapBox<(T, i32)>;\n    fn clone(&self) -> Self::Cloned { WrapBox::<(T, i32)> { val: (self.val.0, self.val.1) } }\n}\nfn f(p: Phi<WrapBox<(bool, bool)>>) {\n    p.\n}\n", 11, 6, {"map", "reveal"}, set()),
                ("sem_broken_clone_body.sal", "module sem_broken_clone_body;\nstruct BrokenBody {\n    x: i32;\n    fn clone(&self) -> BrokenBody { 0 }\n}\nfn f(p: Phi<BrokenBody>) {\n    p.\n}\n", 6, 6, {"map", "reveal"}, set()),
            ]
            sem_reqs = [{"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"rootUri": tmp.as_uri(), "capabilities": {}}}]
            for idx, (fname, code, line, ch, _, _) in enumerate(sem_cases, start=2):
                p = tmp / fname
                p.write_text(code, encoding="utf-8")
                u = p.as_uri()
                sem_reqs.append({"jsonrpc": "2.0", "method": "textDocument/didOpen", "params": {"textDocument": {"uri": u, "languageId": "salus", "version": 1, "text": code}}})
                sem_reqs.append({"jsonrpc": "2.0", "id": idx, "method": "textDocument/completion", "params": {"textDocument": {"uri": u}, "position": {"line": line, "character": ch}}})
            sem_reqs.append({"jsonrpc": "2.0", "id": 100, "method": "shutdown", "params": None})
            sem_reqs.append({"jsonrpc": "2.0", "method": "exit", "params": None})
            sem_res = self.run_salus("lsp", input_data=b"".join(_lsp_frame(m) for m in sem_reqs))
            self.assertEqual(sem_res.returncode, 0, sem_res.stderr.decode("utf-8", errors="replace"))
            sem_by_id = {m["id"]: m["result"] for m in _read_lsp_messages(sem_res.stdout) if "id" in m}
            for idx, (fname, _, _, _, want, must_have) in enumerate(sem_cases, start=2):
                got = labels_of(sem_by_id[idx])
                if want is not None:
                    self.assertEqual(got, want, f"{fname}: {got}")
                else:
                    if "clone" in must_have:
                        self.assertIn("clone", got, f"{fname}: {got}")
                    else:
                        self.assertNotIn("clone", got, f"{fname}: {got}")
                    for lbl in must_have:
                        self.assertIn(lbl, got, f"{fname}: {got}")


if __name__ == "__main__":
    unittest.main(argv=UNITTEST_ARGV)
