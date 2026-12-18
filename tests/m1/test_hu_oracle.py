"""Run the independent HU oracle on its fixed 42-case synthetic inventory."""

from pathlib import Path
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


if __name__ == "__main__":
    unittest.main()
