"""3-engine acceptance tests for general filesystem I/O and expanded buffer limits.

Verifies file::write, file::append, file::exists, file::size, file::remove,
fs::mkdir_all, fs::list_dir, and >1 MiB buffer allocation across AST, MIR,
and LLVM native engines.
"""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"


FS_PROGRAM = """module fs_io_test;

export fn main() {
    let base = env::arg(0);
    let sub = f"{base}/nested/dir";
    io::println(f"mkdir1={fs::mkdir_all(sub)}");
    io::println(f"mkdir2={fs::mkdir_all(sub)}");

    let f1 = f"{sub}/alpha.txt";
    let f2 = f"{sub}/beta.txt";
    io::println(f"exists_before={file::exists(f1)}");
    io::println(f"size_missing={file::size(f1)}");

    let b1 = bytes::from_text("hello", 64);
    io::println(f"write1={file::write(f1, b1)}");
    let b2 = bytes::from_text("world-v2", 64);
    io::println(f"write2={file::write(f1, b2)}");
    let b3 = bytes::from_text("-tail", 64);
    io::println(f"append={file::append(f1, b3)}");

    io::println(f"exists_after={file::exists(f1)}");
    io::println(f"size_after={file::size(f1)}");

    let loaded = bytes::new(64);
    io::println(f"read_n={file::read(f1, loaded)}");
    io::println(f"content={bytes::to_text(loaded)}");

    let b4 = bytes::from_text("second", 64);
    io::println(f"write_f2={file::write(f2, b4)}");
    io::println(f"list={fs::list_dir(sub)}");

    io::println(f"remove_f1={file::remove(f1)}");
    io::println(f"exists_removed={file::exists(f1)}");
    io::println(f"remove_missing={file::remove(f1)}");

    let large = bytes::new(2097152);
    bytes::push(large, 65);
    bytes::push(large, 66);
    io::println(f"large_len={bytes::len(large)}");
}
"""

BAD_DIR_PROGRAM = """module fs_bad_dir;

export fn main() {
    let _ = fs::list_dir("/nonexistent_salus_dir_xyz_98765");
}
"""


class FilesystemIoTest(unittest.TestCase):
    EXPECTED = (
        "mkdir1=0\n"
        "mkdir2=0\n"
        "exists_before=0\n"
        "size_missing=-1\n"
        "write1=5\n"
        "write2=8\n"
        "append=5\n"
        "exists_after=1\n"
        "size_after=13\n"
        "read_n=13\n"
        "content=world-v2-tail\n"
        "write_f2=6\n"
        "list=alpha.txt\n"
        "beta.txt\n"
        "remove_f1=0\n"
        "exists_removed=0\n"
        "remove_missing=-1\n"
        "large_len=2\n"
    )

    def test_three_engines_filesystem_roundtrip(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "fs_test.sal"
            src.write_text(FS_PROGRAM, encoding="utf-8")

            # AST
            ast_dir = Path(tmp) / "ast_work"
            ast_dir.mkdir()
            ast = subprocess.run(
                [str(BINARY), "run", "--engine", "ast", str(src), "--", str(ast_dir)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(ast.returncode, 0, ast.stderr)
            self.assertEqual(ast.stdout, self.EXPECTED)

            # MIR
            mir_dir = Path(tmp) / "mir_work"
            mir_dir.mkdir()
            mir = subprocess.run(
                [str(BINARY), "run", "--engine", "mir", str(src), "--", str(mir_dir)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(mir.returncode, 0, mir.stderr)
            self.assertEqual(mir.stdout, self.EXPECTED)

            # LLVM native
            exe = Path(tmp) / "fs_native"
            built = subprocess.run(
                [str(BINARY), "build", "-o", str(exe), str(src)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            nat_dir = Path(tmp) / "nat_work"
            nat_dir.mkdir()
            nat = subprocess.run(
                [str(exe), str(nat_dir)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(nat.returncode, 0, nat.stderr)
            self.assertEqual(nat.stdout, self.EXPECTED)

    def test_list_dir_missing_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "bad_dir.sal"
            src.write_text(BAD_DIR_PROGRAM, encoding="utf-8")
            for engine in ("ast", "mir"):
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(src)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 1)
                self.assertIn("cannot open directory", res.stderr)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
