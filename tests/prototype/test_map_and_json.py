"""3-engine acceptance tests for StrMap associative collection and RFC 8259 JSON helpers."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"


MAP_JSON_PROGRAM = """module map_json_demo;

fn populate(m: &mut StrMap) {
    map::set(m, "ae_title", "SALUS_GW");
    map::set(m, "host", "pacs.hospital.local");
    map::set(m, "port", "11112");
    map::set(m, "port", "2762");
}

export fn main() {
    let cfg = map::new();
    populate(cfg);
    io::println(f"len={map::len(cfg)}");
    io::println(f"has_host={map::has(cfg, "host")} has_x={map::has(cfg, "x")}");
    io::println(f"port={map::get(cfg, "port")} missing={map::get(cfg, "x")}");
    io::println(f"keys={map::keys(cfg)}");
    io::println(f"rm_host={map::remove(cfg, "host")} rm_again={map::remove(cfg, "host")}");
    io::println(f"len_after={map::len(cfg)}");

    let doc = "{\\"resourceType\\":\\"Patient\\",\\"meta\\":{\\"versionId\\":\\"4\\",\\"seq\\":1024},\\"active\\":true}";
    io::println(f"valid={json::valid(doc)} bad={json::valid("{broken")}");
    io::println(f"has_rt={json::has(doc, "resourceType")} has_seq={json::has(doc, "meta.seq")} has_no={json::has(doc, "meta.none")}");
    io::println(f"rt={json::get_str(doc, "resourceType")} ver={json::get_str(doc, "meta.versionId")}");
    io::println(f"seq={json::get_i64(doc, "meta.seq")}");
    io::println(f"esc={json::escape("a\\"b\\\\c\\nd")}");
    map::drop(cfg);
}
"""

BAD_JSON_GET = """module bad_json_get;

export fn main() {
    let _ = json::get_str("{\\"x\\":123}", "x");
}
"""


class MapAndJsonTest(unittest.TestCase):
    EXPECTED = (
        "len=3\n"
        "has_host=1 has_x=0\n"
        "port=2762 missing=\n"
        "keys=ae_title\n"
        "host\n"
        "port\n"
        "rm_host=1 rm_again=0\n"
        "len_after=2\n"
        "valid=1 bad=0\n"
        "has_rt=1 has_seq=1 has_no=0\n"
        "rt=Patient ver=4\n"
        "seq=1024\n"
        'esc=a\\"b\\\\c\\nd\n'
    )

    def test_three_engines_map_and_json(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "map_json.sal"
            src.write_text(MAP_JSON_PROGRAM, encoding="utf-8")

            for engine in ("ast", "mir"):
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(src)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(res.stdout, self.EXPECTED)

            exe = Path(tmp) / "map_json_native"
            built = subprocess.run(
                [str(BINARY), "build", "-o", str(exe), str(src)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            nat = subprocess.run([str(exe)], cwd=ROOT, text=True, capture_output=True, check=False)
            self.assertEqual(nat.returncode, 0, nat.stderr)
            self.assertEqual(nat.stdout, self.EXPECTED)

    def test_json_fail_closed_type_mismatch(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "bad_json.sal"
            src.write_text(BAD_JSON_GET, encoding="utf-8")
            for engine in ("ast", "mir"):
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(src)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 1)
                self.assertIn("JSON value is not a string", res.stderr)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
