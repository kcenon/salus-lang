#!/usr/bin/env python3
"""Product C99 PACS bridge and DICOM framing fuzzing suite for G3b evidence (#531)."""

from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import product_fuzz_evidence as pfe  # noqa: E402

SALUS = Path(os.environ.get("SALUS_BIN", str(ROOT / "compiler/prototype/build/salus")))
FUZZ_SEED = pfe.DEFAULT_SEED
FUZZ_RUNS = 64


class G3bProductFuzzTests(unittest.TestCase):
    def test_g3b_product_fuzz_targets_and_evidence_contract(self) -> None:
        if "SALUS_BIN" not in os.environ and not SALUS.is_file():
            self.skipTest(f"salus binary not built at {SALUS}")
        report = pfe.run_suite("g3b", salus_bin=SALUS, seed=FUZZ_SEED, runs=FUZZ_RUNS)
        pfe.validate_product_fuzz_evidence(report, suite="g3b")
        self.assertEqual(report["failures"], 0)
        self.assertEqual(report["errors"], 0)
        self.assertEqual(report["targets_run"], 2)


def main(argv: list[str]) -> int:
    global SALUS, FUZZ_SEED, FUZZ_RUNS
    parser = argparse.ArgumentParser(description=__doc__, add_help=False)
    parser.add_argument("--report-json", type=Path, help="Write fuzzing report JSON to path")
    parser.add_argument("--runs", type=int, default=None, help="Bounded runs per target")
    parser.add_argument("--seed", type=int, default=FUZZ_SEED, help="Fuzz seed")
    parser.add_argument("--salus", type=Path, help="Path to salus binary")
    args, remaining = parser.parse_known_args(argv)

    if remaining and not remaining[0].startswith("-"):
        SALUS = Path(remaining.pop(0)).resolve()
    if args.salus is not None:
        SALUS = args.salus.resolve()
    FUZZ_SEED = args.seed
    if args.runs is not None:
        FUZZ_RUNS = args.runs
    elif args.report_json is not None:
        FUZZ_RUNS = pfe.DEFAULT_RUNS

    if args.report_json is None:
        unittest.main(argv=[sys.argv[0], *remaining])
        return 0

    report = pfe.run_suite("g3b", salus_bin=SALUS, seed=FUZZ_SEED, runs=FUZZ_RUNS)
    pfe.validate_product_fuzz_evidence(report, suite="g3b")
    args.report_json.parent.mkdir(parents=True, exist_ok=True)
    args.report_json.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    sys.stdout.write(
        f"OK: g3b product fuzz ({report['fuzz_engine']}, {report['targets_run']} targets, "
        f"runs={report['runs_per_target']}, failures={report['failures']})\n"
    )
    return 0 if report["failures"] == 0 and report["errors"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
