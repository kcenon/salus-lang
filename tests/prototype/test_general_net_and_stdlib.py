"""3-engine acceptance tests for general IPv4/IPv6/DNS TCP networking and std.* module loader."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
BINARY = ROOT / "compiler/prototype/build/salus"


STDLIB_NET_PROGRAM = """module stdlib_net_demo;

import salus.env;
import salus.fs;
import salus.json;
import salus.net;

export fn main() {
    let work = env::arg(0);
    let cfg_path = f"{work}/gateway.json";
    let cfg = "{\\"service\\":\\"hl7-gw\\",\\"port\\":11112}";
    let _ = fs::write_text(cfg_path, cfg);
    let loaded = fs::read_text(cfg_path, 256);
    io::println(f"exists={fs::exists(cfg_path)} valid={json::is_valid(loaded)}");
    io::println(f"svc={json::get_str(loaded, "service")} port={json::get_i64(loaded, "port")}");

    let listener = net::listen("127.0.0.1", 0);
    let bound = net::port(listener);
    let client = net::connect("localhost", bound, 2000);
    let server = net::accept(listener, 2000);

    let req = bytes::from_text("PING|A01", 64);
    let sent = net::write(client, req, 2000);
    let recv_buf = bytes::new(64);
    let got = net::read(server, recv_buf, 8, 2000);
    io::println(f"sent={sent} got={got} msg={bytes::to_text(recv_buf)}");

    let reply = bytes::from_text("ACK|AA", 64);
    let _ = net::write(server, reply, 2000);
    let reply_buf = bytes::new(64);
    let rgot = net::read(client, reply_buf, 6, 2000);
    io::println(f"rgot={rgot} ack={bytes::to_text(reply_buf)}");

    let closed_listener = net::listen("127.0.0.1", 0);
    let dead_port = net::port(closed_listener);
    tcp::close_listener(closed_listener);
    let failed = net::try_connect("127.0.0.1", dead_port, 500);
    io::println(f"failed_nonzero={net::connect_status(failed) != 0}");
}
"""


class GeneralNetAndStdlibTest(unittest.TestCase):
    EXPECTED = (
        "exists=true valid=true\n"
        "svc=hl7-gw port=11112\n"
        "sent=8 got=8 msg=PING|A01\n"
        "rgot=6 ack=ACK|AA\n"
        "failed_nonzero=true\n"
    )

    def test_three_engines_stdlib_and_general_tcp(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            src = tmp_path / "app.sal"
            src.write_text(STDLIB_NET_PROGRAM, encoding="utf-8")

            for engine in ("ast", "mir"):
                work = tmp_path / f"work_{engine}"
                work.mkdir()
                res = subprocess.run(
                    [str(BINARY), "run", "--engine", engine, str(src), "--", str(work)],
                    cwd=ROOT, text=True, capture_output=True, check=False,
                )
                self.assertEqual(res.returncode, 0, res.stderr)
                self.assertEqual(res.stdout, self.EXPECTED)

            exe = tmp_path / "stdlib_net_native"
            built = subprocess.run(
                [str(BINARY), "build", "-o", str(exe), str(src)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(built.returncode, 0, built.stderr)
            nat_work = tmp_path / "work_native"
            nat_work.mkdir()
            nat = subprocess.run(
                [str(exe), str(nat_work)],
                cwd=ROOT, text=True, capture_output=True, check=False,
            )
            self.assertEqual(nat.returncode, 0, nat.stderr)
            self.assertEqual(nat.stdout, self.EXPECTED)


if __name__ == "__main__":
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-"):
        BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
