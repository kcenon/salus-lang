"""Run the independent HU oracle on its fixed 42-case synthetic inventory."""

from pathlib import Path
import subprocess
import sys
import unittest


ROOT = Path(__file__).resolve().parents[2]


class HuOracle(unittest.TestCase):
    def test_fixed_synthetic_cell_affine_padding_and_scope_cases(self):
        result = subprocess.run(
            [sys.executable, "-IB", ROOT / "review/m1-hu/oracle.py"],
            cwd=ROOT, capture_output=True, text=True, timeout=10,
        )
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, "42/42 matched: cell=10, affine=6, padding=3, invalid=17, outside-scope=6\n", ""))


if __name__ == "__main__":
    unittest.main()
