"""Run the independent HU oracle on its fixed 42-case synthetic inventory."""

import json
from pathlib import Path
import random
import subprocess
import sys
import unittest


ROOT = Path(__file__).resolve().parents[2]
sys_path = str(ROOT / "review" / "m1-hu")


class HuOracle(unittest.TestCase):
    def test_fixed_synthetic_cell_affine_padding_and_scope_cases(self):
        result = subprocess.run(
            [sys.executable, "-IB", ROOT / "review/m1-hu/oracle.py"],
            cwd=ROOT, capture_output=True, text=True, timeout=10,
        )
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, "42/42 matched: cell=10, affine=6, padding=3, invalid=17, outside-scope=6\n", ""))

    def test_non_ct_modality_and_modality_lut_sequence_rejected(self):
        import json
        import sys
        if sys_path not in sys.path:
            sys.path.insert(0, sys_path)
        import oracle as hu_oracle  # noqa: E402

        corpus = json.loads((ROOT / "review" / "m1-hu" / "corpus.json").read_text(encoding="utf-8"))
        defaults = corpus["defaults"]
        for extra, expected_reason in (
            ({"modality": "MR"}, "modality"),
            ({"modality": "PT"}, "modality"),
            ({"modality_lut_sequence": [{"LUTDescriptor": [256, 0, 16]}]}, "modality-lut"),
        ):
            meta = defaults | extra
            with self.assertRaises(hu_oracle.Rejected) as ctx:
                hu_oracle.convert(meta, "0100", 1)
            self.assertEqual(ctx.exception.result, {"status": "outside-scope", "reason": expected_reason})

    def test_ct_hu_oracle_fuzz_handles_arbitrary_metadata_without_crash(self):
        if sys_path not in sys.path:
            sys.path.insert(0, sys_path)
        import oracle as hu_oracle  # noqa: E402

        corpus = json.loads((ROOT / "review" / "m1-hu" / "corpus.json").read_text(encoding="utf-8"))
        defaults = corpus["defaults"]
        rng = random.Random(20261210 + 7)
        for _ in range(300):
            meta = dict(defaults)
            choice = rng.randint(0, 7)
            if choice == 0:
                meta["slope"] = rng.choice(["", "nan", "inf", "1e999", "0", "-0", "1e-500", "abc", "12345678901234567"])
            elif choice == 1:
                meta["intercept"] = rng.choice(["", "inf", "1e500", "1 2", None])
            elif choice == 2:
                meta["stored"] = rng.choice([0, 8, 11, 17, 32, -1])
            elif choice == 3:
                meta["high_bit"] = rng.choice([0, 7, 15, 16, -1])
            elif choice == 4:
                meta["representation"] = rng.choice([-1, 2, 99])
            elif choice == 5:
                meta["padding"] = rng.choice([-99999, 99999, "bad", 12])
                meta["padding_limit"] = rng.choice([10, 99999, None])
            elif choice == 6:
                meta["iod"] = rng.choice(["enhanced-ct", "mr", ""])
            else:
                meta["transfer"] = rng.choice(["explicit-be", "jpeg-2000", ""])

            pixel_hex = rng.choice(["0100", "", "zz", "01", "ffff0000"])
            count = rng.choice([0, 1, 2, -1])
            try:
                res = hu_oracle.convert(meta, pixel_hex, count)
                self.assertEqual(res["status"], "hu")
            except hu_oracle.Rejected as rej:
                self.assertIn(rej.result["status"], ("invalid", "outside-scope"))


if __name__ == "__main__":
    unittest.main()
