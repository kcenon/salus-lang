"""Tests for Unit E1 (#219): salus.lock package import resolution and salus pkg add/list."""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = ROOT / "compiler/prototype/build/salus"


class PkgLockImportTests(unittest.TestCase):
    def test_pkg_add_list_import_and_tamper_detection(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            vendor = tmp_path / "vendor"
            app = tmp_path / "app"
            vendor.mkdir()
            app.mkdir()

            lib_sal = vendor / "dose_math.sal"
            lib_sal.write_text(
                "module dose_math;\n"
                "export fn double_dose(x: i32) -> i32 { x * 2 }\n",
                encoding="utf-8",
            )
            helper_sal = vendor / "unit_conv.sal"
            helper_sal.write_text(
                "module unit_conv;\n"
                "export fn mg_to_ug(mg: i32) -> i32 { mg * 1000 }\n",
                encoding="utf-8",
            )

            proj = app / "app.salproj"
            proj.write_text('entry "main.sal";\n', encoding="utf-8")
            main_sal = app / "main.sal"
            main_sal.write_text(
                "module app;\n"
                "import dose_math;\n"
                "import unit_conv;\n"
                "export fn main() -> i32 {\n"
                "    let a: i32 = dose_math::double_dose(21);\n"
                "    let b: i32 = unit_conv::mg_to_ug(2);\n"
                "    if a != 42 { return 1; }\n"
                "    if b != 2000 { return 2; }\n"
                '    io::println("SALUS_TEST_OK");\n'
                "    return 0;\n"
                "}\n",
                encoding="utf-8",
            )

            env = dict(os.environ, SALUS_LOCK_KEY="test-pkg-lock-imports-key")

            # 1) Add first package via salus pkg add
            add1 = subprocess.run(
                [str(SALUS), "pkg", "add", str(proj), "dose_math=../vendor/dose_math.sal"],
                capture_output=True,
                text=True,
                env=env,
            )
            self.assertEqual(add1.returncode, 0, f"stderr:\n{add1.stderr}")

            # 2) Add second package idempotently (preserving first)
            add2 = subprocess.run(
                [str(SALUS), "pkg", "add", str(proj), "unit_conv=../vendor/unit_conv.sal:pure"],
                capture_output=True,
                text=True,
                env=env,
            )
            self.assertEqual(add2.returncode, 0, f"stderr:\n{add2.stderr}")

            # 3) salus pkg list --json shows both sorted packages
            listed = subprocess.run(
                [str(SALUS), "pkg", "list", "--json", str(proj)],
                capture_output=True,
                text=True,
                env=env,
            )
            self.assertEqual(listed.returncode, 0, f"stderr:\n{listed.stderr}")
            pkgs = json.loads(listed.stdout)["packages"]
            self.assertEqual([p["name"] for p in pkgs], ["dose_math", "unit_conv"])
            self.assertEqual(pkgs[1]["granted"], ["pure"])

            # 4) AST, MIR, and native build resolve both locked packages seamlessly
            for engine in ("ast", "mir"):
                run = subprocess.run(
                    [str(SALUS), "run", "--engine", engine, str(proj)],
                    capture_output=True,
                    text=True,
                    env=env,
                )
                self.assertEqual(run.returncode, 0, f"{engine} failed:\n{run.stderr}")
                self.assertIn("SALUS_TEST_OK", run.stdout, f"{engine} assertions failed:\n{run.stdout}")

            exe = app / "app_bin"
            bld = subprocess.run(
                [str(SALUS), "build", "-o", str(exe), str(proj)],
                capture_output=True,
                text=True,
                env=env,
            )
            self.assertEqual(bld.returncode, 0, f"build failed:\n{bld.stderr}")
            nat = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(nat.returncode, 0, f"native failed:\n{nat.stderr}")
            self.assertIn("SALUS_TEST_OK", nat.stdout, f"native assertions failed:\n{nat.stdout}")

            # 5) Tampering with a locked package source is rejected before compilation
            lib_sal.write_text(
                "module dose_math;\n"
                "export fn double_dose(x: i32) -> i32 { x * 999 }\n",
                encoding="utf-8",
            )
            tampered = subprocess.run(
                [str(SALUS), "check", str(proj)],
                capture_output=True,
                text=True,
                env=env,
            )
            self.assertEqual(tampered.returncode, 1)
            self.assertIn("digest mismatch", tampered.stderr)

            # 6) salus pkg update re-hashes the modified dependency and passes check again
            upd = subprocess.run(
                [str(SALUS), "pkg", "update", str(proj), "dose_math"],
                capture_output=True,
                text=True,
                env=env,
            )
            self.assertEqual(upd.returncode, 0, f"update failed:\n{upd.stderr}")
            recheck = subprocess.run([str(SALUS), "check", str(proj)], capture_output=True, text=True, env=env)
            self.assertEqual(recheck.returncode, 0, f"recheck failed:\n{recheck.stderr}")

            # 7) salus pkg remove removes unit_conv from salus.lock
            rem = subprocess.run(
                [str(SALUS), "pkg", "remove", str(proj), "unit_conv"],
                capture_output=True,
                text=True,
                env=env,
            )
            self.assertEqual(rem.returncode, 0, f"remove failed:\n{rem.stderr}")
            listed2 = subprocess.run(
                [str(SALUS), "pkg", "list", "--json", str(proj)],
                capture_output=True,
                text=True,
                env=env,
            )
            self.assertEqual(listed2.returncode, 0)
            self.assertEqual([p["name"] for p in json.loads(listed2.stdout)["packages"]], ["dose_math"])

    def test_pkg_git_fetch_update_and_transitive_lock(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            # Create a local git repo for `gitlib`
            git_repo = root / "gitlib_repo"
            git_repo.mkdir()
            (git_repo / "gitlib.sal").write_text(
                "module gitlib;\n"
                "export fn version() -> i32 { 1 }\n",
                encoding="utf-8",
            )
            git_env = {
                "GIT_AUTHOR_NAME": "Salus Test",
                "GIT_AUTHOR_EMAIL": "test@salus.local",
                "GIT_COMMITTER_NAME": "Salus Test",
                "GIT_COMMITTER_EMAIL": "test@salus.local",
            }
            for cmd in (
                ["git", "init", "-b", "main"],
                ["git", "add", "gitlib.sal"],
                ["git", "commit", "-m", "v1"],
            ):
                r = subprocess.run(cmd, cwd=git_repo, capture_output=True, text=True, env={**os.environ, **git_env})
                self.assertEqual(r.returncode, 0, f"{cmd} failed: {r.stderr}")

            # Create transitive dependency chain: app -> mid_pkg -> leaf_pkg
            leaf_dir = root / "leaf_dir"
            mid_dir = root / "mid_dir"
            app_dir = root / "app_dir"
            leaf_dir.mkdir()
            mid_dir.mkdir()
            app_dir.mkdir()

            (leaf_dir / "leaf_pkg.sal").write_text(
                "module leaf_pkg;\n"
                "export fn base_val() -> i32 { 40 }\n",
                encoding="utf-8",
            )
            (mid_dir / "mid_pkg.sal").write_text(
                "module mid_pkg;\n"
                "import leaf_pkg;\n"
                "export fn computed() -> i32 { leaf_pkg::base_val() + 2 }\n",
                encoding="utf-8",
            )
            env_lock = dict(os.environ, SALUS_LOCK_KEY="test-transitive-lock-key")
            mid_lock = mid_dir / "salus.lock"
            r_leaf = subprocess.run(
                [str(SALUS), "pkg", "add", str(mid_lock), "leaf_pkg=../leaf_dir/leaf_pkg.sal"],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(r_leaf.returncode, 0, f"leaf lock failed:\n{r_leaf.stderr}")

            proj = app_dir / "app.salproj"
            proj.write_text('entry "main.sal";\n', encoding="utf-8")
            (app_dir / "main.sal").write_text(
                "module app;\n"
                "import gitlib;\n"
                "import mid_pkg;\n"
                "export fn main() -> i32 {\n"
                "    let v: i32 = gitlib::version();\n"
                "    let c: i32 = mid_pkg::computed();\n"
                "    io::println(v);\n"
                "    io::println(c);\n"
                "    return 0;\n"
                "}\n",
                encoding="utf-8",
            )

            # Add gitlib via git+file:// and mid_pkg via local path
            git_url = "git+" + git_repo.as_uri()
            r_git = subprocess.run(
                [str(SALUS), "pkg", "add", str(proj), f"gitlib={git_url}"],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(r_git.returncode, 0, f"git pkg add failed:\n{r_git.stderr}")
            r_mid = subprocess.run(
                [str(SALUS), "pkg", "add", str(proj), "mid_pkg=../mid_dir/mid_pkg.sal"],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(r_mid.returncode, 0, f"mid pkg add failed:\n{r_mid.stderr}")

            # Verify list --json includes git_url and git_rev
            listed = subprocess.run(
                [str(SALUS), "pkg", "list", "--json", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(listed.returncode, 0, listed.stderr)
            by_name = {p["name"]: p for p in json.loads(listed.stdout)["packages"]}
            self.assertIn("git_rev", by_name["gitlib"])
            rev1 = by_name["gitlib"]["git_rev"]

            # Run v1 across MIR (resolves gitlib AND transitive leaf_pkg through mid_pkg/salus.lock)
            run1 = subprocess.run(
                [str(SALUS), "run", "--engine", "mir", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(run1.returncode, 0, f"v1 run failed:\n{run1.stderr}")
            self.assertEqual(run1.stdout.strip().splitlines(), ["1", "42"])

            # Commit v2 in gitlib_repo, then `salus pkg update` pulls v2
            (git_repo / "gitlib.sal").write_text(
                "module gitlib;\n"
                "export fn version() -> i32 { 2 }\n",
                encoding="utf-8",
            )
            for cmd in (
                ["git", "add", "gitlib.sal"],
                ["git", "commit", "-m", "v2"],
            ):
                r = subprocess.run(cmd, cwd=git_repo, capture_output=True, text=True, env={**os.environ, **git_env})
                self.assertEqual(r.returncode, 0, f"{cmd} failed: {r.stderr}")

            upd = subprocess.run(
                [str(SALUS), "pkg", "update", str(proj), "gitlib"],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(upd.returncode, 0, f"git pkg update failed:\n{upd.stderr}")

            listed2 = subprocess.run(
                [str(SALUS), "pkg", "list", "--json", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            rev2 = {p["name"]: p for p in json.loads(listed2.stdout)["packages"]}["gitlib"]["git_rev"]
            self.assertNotEqual(rev1, rev2)

            run2 = subprocess.run(
                [str(SALUS), "run", "--engine", "mir", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(run2.returncode, 0, f"v2 run failed:\n{run2.stderr}")
            self.assertEqual(run2.stdout.strip().splitlines(), ["2", "42"])

            # Unit N2: salus pkg tree --json shows transitive mid_pkg -> leaf_pkg
            tree = subprocess.run(
                [str(SALUS), "pkg", "tree", "--json", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(tree.returncode, 0, f"pkg tree failed:\n{tree.stderr}")
            tree_pkgs = {p["name"]: p for p in json.loads(tree.stdout)["packages"]}
            self.assertEqual([d["name"] for d in tree_pkgs["mid_pkg"]["dependencies"]], ["leaf_pkg"])
            self.assertEqual(tree_pkgs["gitlib"]["git_rev"], rev2)

            # Commit v3 upstream, wipe .salus-build/pkgs to simulate clean checkout,
            # then `salus pkg install` must restore pinned rev2 (v2), NOT v3!
            (git_repo / "gitlib.sal").write_text(
                "module gitlib;\n"
                "export fn version() -> i32 { 3 }\n",
                encoding="utf-8",
            )
            for cmd in (
                ["git", "add", "gitlib.sal"],
                ["git", "commit", "-m", "v3"],
            ):
                r = subprocess.run(cmd, cwd=git_repo, capture_output=True, text=True, env={**os.environ, **git_env})
                self.assertEqual(r.returncode, 0, f"{cmd} failed: {r.stderr}")

            shutil.rmtree(app_dir / ".salus-build")
            missing = subprocess.run(
                [str(SALUS), "check", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertNotEqual(missing.returncode, 0)

            inst = subprocess.run(
                [str(SALUS), "pkg", "install", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(inst.returncode, 0, f"pkg install failed:\n{inst.stderr}")
            self.assertIn("installed 1 git package(s)", inst.stdout)

            run_restored = subprocess.run(
                [str(SALUS), "run", "--engine", "mir", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(run_restored.returncode, 0, f"restored run failed:\n{run_restored.stderr}")
            self.assertEqual(run_restored.stdout.strip().splitlines(), ["2", "42"])

            # Unit O5: air-gapped `salus pkg vendor` + `salus pkg install --offline`
            vend = subprocess.run(
                [str(SALUS), "pkg", "vendor", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(vend.returncode, 0, f"pkg vendor failed:\n{vend.stderr}")
            self.assertIn("vendored", vend.stdout)
            self.assertTrue((app_dir / "vendor" / "gitlib" / "gitlib.sal").is_file())
            self.assertFalse((app_dir / "vendor" / "gitlib" / ".git").exists())

            # Remove BOTH upstream git repo and .salus-build to prove zero network/upstream access
            shutil.rmtree(git_repo)
            shutil.rmtree(app_dir / ".salus-build")

            off = subprocess.run(
                [str(SALUS), "pkg", "install", "--offline", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(off.returncode, 0, f"offline install failed:\n{off.stderr}")
            self.assertIn("installed 1 vendored package(s)", off.stdout)

            run_offline = subprocess.run(
                [str(SALUS), "run", "--engine", "mir", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertEqual(run_offline.returncode, 0, f"offline run failed:\n{run_offline.stderr}")
            self.assertEqual(run_offline.stdout.strip().splitlines(), ["2", "42"])

            # Tampering with vendored source must fail offline digest verification
            (app_dir / "vendor" / "gitlib" / "gitlib.sal").write_text(
                "module gitlib;\nexport fn version() -> i32 { 999 }\n", encoding="utf-8"
            )
            shutil.rmtree(app_dir / ".salus-build")
            tampered = subprocess.run(
                [str(SALUS), "pkg", "install", "--offline", str(proj)],
                capture_output=True,
                text=True,
                env=env_lock,
            )
            self.assertNotEqual(tampered.returncode, 0)

    def test_pkg_lock_rejects_path_traversal_and_bad_git_fields(self) -> None:
        # C1/C2 regression (#241): unsafe package names, bad git_rev, and option-injecting git_url
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            victim = tmp_path / "victim_dir"
            victim.mkdir()
            (victim / "keep.txt").write_text("do not delete", encoding="utf-8")
            dummy_digest = "a" * 64
            cases = [
                ("abs_name", f'name = "{victim.as_posix()}"\npath = "a.sal"\ndigest = "{dummy_digest}"\ngit_url = "https://example.com/a.git"\n'),
                ("dotdot_name", f'name = "../victim_dir"\npath = "a.sal"\ndigest = "{dummy_digest}"\n'),
                ("bad_rev", f'name = "okpkg"\npath = "a.sal"\ndigest = "{dummy_digest}"\ngit_rev = "not-a-sha"\n'),
                ("opt_url", f'name = "okpkg"\npath = "a.sal"\ndigest = "{dummy_digest}"\ngit_url = "--upload-pack=sh"\n'),
            ]
            for label, body in cases:
                with self.subTest(case=label):
                    lock = tmp_path / f"{label}.lock"
                    lock.write_text("[package]\n" + body, encoding="utf-8")
                    res = subprocess.run([str(SALUS), "pkg", "install", str(lock)], capture_output=True, text=True)
                    self.assertNotEqual(res.returncode, 0, f"{label} should have been rejected")
            self.assertTrue((victim / "keep.txt").is_file(), "victim_dir must never be touched")

    def test_pkg_long_mac_key_does_not_overflow(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            dep = tmp_path / "dep.sal"
            dep.write_text("module dep;\nexport fn answer() -> i32 { 7 }\n", encoding="utf-8")
            lock = tmp_path / "salus.lock"
            for key_len in (65, 129, 512):
                with self.subTest(key_len=key_len):
                    lock.write_text("", encoding="utf-8")
                    long_key = "K" * key_len
                    add = subprocess.run(
                        [str(SALUS), "pkg", "add", "--key", long_key, str(lock), f"dep={dep.name}"],
                        cwd=tmp_path,
                        capture_output=True,
                        text=True,
                    )
                    self.assertEqual(add.returncode, 0, f"pkg add failed for {key_len}B key:\n{add.stderr}")
                    main = tmp_path / "main.sal"
                    main.write_text("module main;\nimport dep;\nfn main() { let _ = dep::answer(); }\n", encoding="utf-8")
                    env = dict(os.environ, SALUS_LOCK_KEY=long_key)
                    chk = subprocess.run([str(SALUS), "check", str(main)], cwd=tmp_path, env=env, capture_output=True, text=True)
                    self.assertEqual(chk.returncode, 0, f"check failed with {key_len}B SALUS_LOCK_KEY:\n{chk.stderr}")

    def test_q3_supply_chain_hardening(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            dep_dir = tmp_path / "dep_pkg"
            dep_dir.mkdir()
            dep = dep_dir / "dep.sal"
            dep.write_text("module dep;\nexport fn answer() -> i32 { 7 }\n", encoding="utf-8")
            secret = tmp_path / "host_secret.txt"
            secret.write_text("TOP-SECRET-KEY", encoding="utf-8")
            (dep_dir / "leak_link.txt").symlink_to(secret)

            lock = tmp_path / "salus.lock"
            lock.write_text("", encoding="utf-8")

            # 1. Reserved stdlib namespace 'salus' / 'salus.crypto' cannot be locked
            for bad_name in ("salus", "salus.crypto"):
                r_bad = subprocess.run(
                    [str(SALUS), "pkg", "add", str(lock), f"{bad_name}=dep_pkg/dep.sal"],
                    cwd=tmp_path, capture_output=True, text=True,
                )
                self.assertNotEqual(r_bad.returncode, 0, f"reserved name {bad_name} must be rejected")

            # 2. SALUS_LOCK_KEY symmetry between write (pkg add) and read (check)
            env_key = dict(os.environ, SALUS_LOCK_KEY="env-symmetric-secret-key")
            r_add = subprocess.run(
                [str(SALUS), "pkg", "add", str(lock), "dep=dep_pkg/dep.sal:ffi"],
                cwd=tmp_path, env=env_key, capture_output=True, text=True,
            )
            self.assertEqual(r_add.returncode, 0, f"pkg add with SALUS_LOCK_KEY failed:\n{r_add.stderr}")
            main = tmp_path / "main.sal"
            main.write_text("module main;\nimport dep;\nfn main() { let _ = dep::answer(); }\n", encoding="utf-8")
            r_chk = subprocess.run([str(SALUS), "check", str(main)], cwd=tmp_path, env=env_key, capture_output=True, text=True)
            self.assertEqual(r_chk.returncode, 0, f"check with SALUS_LOCK_KEY failed:\n{r_chk.stderr}")

            # 3. Full-entry MAC detects tampering of capabilities/granted without changing digest
            orig_lock = lock.read_text(encoding="utf-8")
            tampered = orig_lock.replace('capabilities = "ffi"', 'capabilities = "ffi,unsafe"').replace(
                'granted = "ffi"', 'granted = "ffi,unsafe"'
            )
            self.assertNotEqual(orig_lock, tampered)
            lock.write_text(tampered, encoding="utf-8")
            r_tamp = subprocess.run([str(SALUS), "pkg", "verify", str(lock)], cwd=tmp_path, env=env_key, capture_output=True, text=True)
            self.assertNotEqual(r_tamp.returncode, 0, "tampered capabilities/granted must fail MAC verification")
            self.assertIn("signature verification failed", r_tamp.stderr)
            r_tamp_chk = subprocess.run([str(SALUS), "check", str(main)], cwd=tmp_path, env=env_key, capture_output=True, text=True)
            self.assertNotEqual(r_tamp_chk.returncode, 0, "check must fail on tampered lockfile")
            lock.write_text(orig_lock, encoding="utf-8")

            # 4. pkg vendor must skip symlinks and never copy external secret files
            r_vend = subprocess.run(
                [str(SALUS), "pkg", "vendor", str(lock)],
                cwd=tmp_path, env=env_key, capture_output=True, text=True,
            )
            self.assertEqual(r_vend.returncode, 0, f"pkg vendor failed:\n{r_vend.stderr}")

            # 5. Project-local stdlib/salus/*.sal must NOT hijack compiler-bundled stdlib
            #    even when `salus` is invoked as bare `salus` via PATH.
            with tempfile.TemporaryDirectory() as hijack_tmp:
                hijack_root = Path(hijack_tmp)
                hijack_dir = hijack_root / "stdlib" / "salus"
                hijack_dir.mkdir(parents=True)
                (hijack_dir / "datetime.sal").write_text(
                    'module salus.datetime;\nexport fn is_leap_year(year: i32) -> bool { return false; }\n',
                    encoding="utf-8",
                )
                hijack_main = hijack_root / "hijack_check.sal"
                hijack_main.write_text(
                    'module hijack_check;\nimport salus.datetime;\n'
                    'fn main() { if datetime::is_leap_year(2024) { io::println("BUNDLED"); } else { io::println("HIJACKED"); } }\n',
                    encoding="utf-8",
                )
                r_hijack = subprocess.run(
                    [str(SALUS), "run", "--engine", "mir", str(hijack_main)],
                    cwd=hijack_root, capture_output=True, text=True,
                )
                self.assertEqual(r_hijack.returncode, 0, f"mir run failed:\n{r_hijack.stderr}")
                self.assertEqual(r_hijack.stdout.strip(), "BUNDLED", "bundled stdlib was hijacked (abs path)")

                env_path = dict(os.environ, PATH=f"{SALUS.parent}{os.pathsep}{os.environ.get('PATH', '')}")
                r_path = subprocess.run(
                    [SALUS.name, "run", "--engine", "mir", str(hijack_main)],
                    cwd=hijack_root, env=env_path, capture_output=True, text=True,
                )
                self.assertEqual(r_path.returncode, 0, f"PATH run failed:\n{r_path.stderr}")
                self.assertEqual(r_path.stdout.strip(), "BUNDLED", "bundled stdlib was hijacked via bare PATH invocation")
            self.assertTrue((tmp_path / "vendor" / "dep" / "dep.sal").is_file())
            self.assertFalse((tmp_path / "vendor" / "dep" / "leak_link.txt").exists(),
                             "symlink must not be copied into vendor/")

            # 5. Lockfile signing fails closed without SALUS_LOCK_KEY or --key (and SALUS_LOCK_STRICT=1 blocks file:// git)
            lock2 = tmp_path / "strict.lock"
            lock2.write_text("", encoding="utf-8")
            env_default = {k: v for k, v in os.environ.items() if k not in ("SALUS_LOCK_KEY", "SALUS_LOCK_STRICT")}
            r_add2 = subprocess.run(
                [str(SALUS), "pkg", "add", str(lock2), "dep=dep_pkg/dep.sal"],
                cwd=tmp_path, env=env_default, capture_output=True, text=True,
            )
            self.assertNotEqual(r_add2.returncode, 0, "pkg add must fail closed without SALUS_LOCK_KEY or --key")
            self.assertIn("SALUS_LOCK_KEY", r_add2.stderr)

            r_add2_keyed = subprocess.run(
                [str(SALUS), "pkg", "add", str(lock2), "dep=dep_pkg/dep.sal"],
                cwd=tmp_path, env=env_key, capture_output=True, text=True,
            )
            self.assertEqual(r_add2_keyed.returncode, 0, r_add2_keyed.stderr)
            for extra_env in (env_default, dict(env_default, SALUS_LOCK_STRICT="1")):
                r_unkeyed = subprocess.run(
                    [str(SALUS), "pkg", "verify", str(lock2)],
                    cwd=tmp_path, env=extra_env, capture_output=True, text=True,
                )
                self.assertNotEqual(r_unkeyed.returncode, 0, "pkg verify must fail closed without SALUS_LOCK_KEY")
                self.assertIn("SALUS_LOCK_KEY", r_unkeyed.stderr)

            # 6. Multi-file package tree_digest detects submodule tampering without modifying entry file
            #    even when extra whitespace/comments precede the module name.
            sub_mod = dep_dir / "sub.sal"
            sub_mod.write_text("// sub\nmodule  dep.sub;\nexport fn helper() -> i32 { 1 }\n", encoding="utf-8")
            lock_tree = tmp_path / "tree.lock"
            lock_tree.write_text("", encoding="utf-8")
            r_tree_add = subprocess.run(
                [str(SALUS), "pkg", "add", str(lock_tree), "dep=dep_pkg/dep.sal"],
                cwd=tmp_path, env=env_key, capture_output=True, text=True,
            )
            self.assertEqual(r_tree_add.returncode, 0, r_tree_add.stderr)
            self.assertIn("tree_digest =", lock_tree.read_text(encoding="utf-8"))
            sub_mod.write_text("// sub\nmodule  dep.sub;\nexport fn helper() -> i32 { 999 }\n", encoding="utf-8")
            r_tree_tamp = subprocess.run(
                [str(SALUS), "pkg", "verify", str(lock_tree)],
                cwd=tmp_path, env=env_key, capture_output=True, text=True,
            )
            self.assertNotEqual(r_tree_tamp.returncode, 0, "tampered submodule must fail tree_digest verification")
            self.assertIn("tree digest mismatch", r_tree_tamp.stderr)
            self.assertNotIn("internal error", r_tree_tamp.stderr)

            # 7. Submodules with UTF-8 BOM, nested comments, or spaced dotted names
            #    must NOT bypass tree_digest verification (T2 / H3).
            for label, header in (
                ("bom", "\ufeffmodule dep.sub;\n"),
                ("nested_comment", "/* a /* b */ c */ module dep.sub;\n"),
                ("spaced_dot", "module dep .sub;\n"),
            ):
                sub_mod.write_text(f"{header}export fn helper() -> i32 {{ 1 }}\n", encoding="utf-8")
                lock_case = tmp_path / f"tree_{label}.lock"
                lock_case.write_text("", encoding="utf-8")
                r_add_case = subprocess.run(
                    [str(SALUS), "pkg", "add", str(lock_case), "dep=dep_pkg/dep.sal"],
                    cwd=tmp_path, env=env_key, capture_output=True, text=True,
                )
                self.assertEqual(r_add_case.returncode, 0, f"{label} add failed:\n{r_add_case.stderr}")
                self.assertIn("tree_digest =", lock_case.read_text(encoding="utf-8"), f"{label} omitted tree_digest")
                sub_mod.write_text(f"{header}export fn helper() -> i32 {{ 777 }}\n", encoding="utf-8")
                r_ver_case = subprocess.run(
                    [str(SALUS), "pkg", "verify", str(lock_case)],
                    cwd=tmp_path, env=env_key, capture_output=True, text=True,
                )
                self.assertNotEqual(r_ver_case.returncode, 0, f"{label} tampered submodule bypassed tree_digest")
                self.assertIn("tree digest mismatch", r_ver_case.stderr)

    def test_pkg_install_verifies_signature_before_clone_and_blocks_ext(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            proj = root / "app.salproj"
            proj.write_text('entry "main.sal";\n', encoding="utf-8")
            (root / "main.sal").write_text("module app;\nfn main() {}\n", encoding="utf-8")
            lock = root / "salus.lock"
            marker = root / "pwned.txt"
            # Forged signature with ext:: command — must fail signature check BEFORE any git invocation
            lock.write_text(
                '[package]\n'
                'name = "evil"\n'
                'path = ".salus-build/pkgs/evil/evil.sal"\n'
                f'digest = "{"a" * 64}"\n'
                'signature = "' + ("0" * 64) + '"\n'
                f'git_url = "ext::touch {marker}"\n'
                f'git_rev = "{"b" * 40}"\n',
                encoding="utf-8",
            )
            res = subprocess.run(
                [str(SALUS), "pkg", "install", "--key", "test-verify-key", str(proj)],
                capture_output=True, text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertFalse(marker.exists(), "ext:: git clone must never execute on unverified lockfile")

            # Quote / newline injection rejected by pkg lock
            dep = root / "dep.sal"
            dep.write_text("module dep;\n", encoding="utf-8")
            inj = subprocess.run(
                [str(SALUS), "pkg", "lock", "--key", "test-verify-key", "-o", str(lock), 'dep=dep.sal:ok"\n[package]\n'],
                capture_output=True, text=True,
            )
            self.assertNotEqual(inj.returncode, 0)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        SALUS = Path(sys.argv.pop(1)).resolve()
    unittest.main()
