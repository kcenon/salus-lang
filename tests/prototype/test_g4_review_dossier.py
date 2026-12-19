#!/usr/bin/env python3
"""Tests for G4 external security and medical domain review dossier (#73, #71)."""

from __future__ import annotations

import copy
import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import g4_review_dossier  # noqa: E402

SALUS = (
    Path(sys.argv[1])
    if len(sys.argv) > 1 and not sys.argv[1].startswith("-")
    else g4_review_dossier.DEFAULT_COMPILER
)


def _approved_synthetic_dossier() -> dict:
    return {
        "technical_prerequisites_status": "pass",
        "external_ra_review": {
            "issue": "#71",
            "status": "passed",
            "blocking_findings": 0,
        },
        "external_pentest": {
            "issue": "#73",
            "status": "passed",
            "unresolved_critical_high": 0,
        },
        "medical_domain_review": {
            "issue": "#73",
            "status": "approved",
            "approved_features": 7,
            "total_features": 7,
        },
    }


class G4ReviewDossierTests(unittest.TestCase):
    def test_security_medical_review_docs_define_scope_without_fabricated_approvals(self) -> None:
        en_doc = (ROOT / "docs/prereg/g4-security-medical-review.md").read_text(encoding="utf-8")
        ko_doc = (ROOT / "docs/prereg/g4-security-medical-review.ko.md").read_text(encoding="utf-8")
        for pid in g4_review_dossier.PENTEST_SURFACES:
            self.assertIn(pid, en_doc)
            self.assertIn(pid, ko_doc)
        for fid in g4_review_dossier.CLINICAL_FEATURE_DOMAINS:
            self.assertIn(fid, en_doc)
            self.assertIn(fid, ko_doc)
        for needle in (
            "[ ] Pass",
            "[ ] Approved",
            "tools/g4_review_dossier.py",
            "examples/hospital_gateway",
            "med.ops",
        ):
            self.assertIn(needle, en_doc)
        self.assertNotIn("[x] Pass", en_doc)
        self.assertNotIn("[x] Approved", en_doc)

    def test_build_dossier_passes_technical_checks_and_stays_fail_closed(self) -> None:
        dossier = g4_review_dossier.build_dossier(compiler=SALUS)
        self.assertEqual(dossier["schema"], "salus-g4-review-dossier-v1")
        self.assertEqual(dossier["technical_prerequisites_status"], "pass")
        # PT-F15 and PT-F16 were reopened by #480 until #482 lands; fail-closed gate stays False.
        self.assertFalse(dossier["personal_milestone_ready"])
        self.assertFalse(dossier["clinical_regulatory_ready"])
        self.assertFalse(dossier["v1_release_ready"])
        self.assertTrue(dossier["kcenon_lock"]["verified"])
        self.assertEqual(dossier["kcenon_lock"]["repository_count"], 9)

        llm_proxy = dossier["llm_proxy_review"]
        self.assertEqual(set(llm_proxy), {"ra_review_71", "pentest_73", "medical_domain_73"})
        for key in llm_proxy:
            self.assertEqual(llm_proxy[key]["decision_ref"], "Decision #23")
            self.assertEqual(llm_proxy[key]["independent_human_reviewers"], 0)
            self.assertIs(llm_proxy[key]["clinical_clearance"], False)
        self.assertEqual(llm_proxy["ra_review_71"]["status"], "verified")
        self.assertTrue(llm_proxy["ra_review_71"]["personal_milestone_ready"])
        self.assertEqual(llm_proxy["ra_review_71"]["blocking_findings"], 0)
        self.assertEqual(llm_proxy["pentest_73"]["status"], "remediation_required")
        self.assertFalse(llm_proxy["pentest_73"]["personal_milestone_ready"])
        self.assertEqual(llm_proxy["pentest_73"]["unresolved_critical_high"], 2)
        self.assertEqual(llm_proxy["pentest_73"]["reopened_findings"], ["PT-F15", "PT-F16"])
        self.assertEqual(llm_proxy["medical_domain_73"]["status"], "verified")
        self.assertTrue(llm_proxy["medical_domain_73"]["personal_milestone_ready"])
        self.assertEqual(llm_proxy["medical_domain_73"]["verified_features"], 7)
        self.assertEqual(
            llm_proxy["medical_domain_73"]["deferred_prototype_boundaries"],
            ["MED-F01", "MED-F05", "MED-F15(2)"],
        )

        for rel in g4_review_dossier.GOVERNANCE_DOCS:
            expected = hashlib.sha256((ROOT / rel).read_bytes()).hexdigest()
            self.assertEqual(dossier["document_sha256"][rel], expected)

        self.assertEqual(dossier["external_ra_review"]["status"], "pending")
        self.assertEqual(dossier["external_pentest"]["status"], "pending")
        self.assertEqual(dossier["medical_domain_review"]["status"], "pending")
        self.assertEqual(dossier["medical_domain_review"]["approved_features"], 0)
        self.assertEqual(dossier["medical_domain_review"]["total_features"], 7)

    def test_evaluate_v1_readiness_is_strictly_fail_closed(self) -> None:
        base = _approved_synthetic_dossier()
        self.assertTrue(g4_review_dossier.evaluate_v1_readiness(base))

        mutations = (
            ("technical_prerequisites_status", "fail"),
            (("external_ra_review", "status"), "pending"),
            (("external_ra_review", "blocking_findings"), 1),
            (("external_ra_review", "blocking_findings"), None),
            (("external_pentest", "status"), "pending"),
            (("external_pentest", "unresolved_critical_high"), 1),
            (("medical_domain_review", "status"), "pending"),
            (("medical_domain_review", "approved_features"), 6),
            (("medical_domain_review", "approved_features"), True),
        )
        for path, val in mutations:
            candidate = copy.deepcopy(base)
            if isinstance(path, tuple):
                candidate[path[0]][path[1]] = val
            else:
                candidate[path] = val
            with self.subTest(path=path, val=val):
                self.assertFalse(g4_review_dossier.evaluate_v1_readiness(candidate))

    def test_evaluate_personal_milestone_readiness_is_fail_closed(self) -> None:
        live_dossier = g4_review_dossier.build_dossier(compiler=SALUS)
        self.assertFalse(g4_review_dossier.evaluate_personal_milestone_readiness(live_dossier))

        base = copy.deepcopy(live_dossier)
        base["llm_proxy_review"]["pentest_73"]["status"] = "verified"
        base["llm_proxy_review"]["pentest_73"]["personal_milestone_ready"] = True
        base["llm_proxy_review"]["pentest_73"]["unresolved_critical_high"] = 0
        self.assertTrue(g4_review_dossier.evaluate_personal_milestone_readiness(base))

        mutations = (
            ("technical_prerequisites_status", "fail"),
            (("llm_proxy_review", "ra_review_71", "status"), "pending"),
            (("llm_proxy_review", "ra_review_71", "blocking_findings"), 1),
            (("llm_proxy_review", "ra_review_71", "independent_human_reviewers"), True),
            (("llm_proxy_review", "pentest_73", "status"), "remediation_required"),
            (("llm_proxy_review", "pentest_73", "unresolved_critical_high"), 1),
            (("llm_proxy_review", "pentest_73", "clinical_clearance"), True),
            (("llm_proxy_review", "medical_domain_73", "verified_features"), 6),
            (("llm_proxy_review", "medical_domain_73", "decision_ref"), "Decision #99"),
        )
        for path, val in mutations:
            candidate = copy.deepcopy(base)
            if isinstance(path, tuple) and len(path) == 3:
                candidate[path[0]][path[1]][path[2]] = val
            else:
                candidate[path] = val
            with self.subTest(path=path, val=val):
                self.assertFalse(g4_review_dossier.evaluate_personal_milestone_readiness(candidate))

    def test_cli_writes_json_output(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out_file = Path(tmp) / "g4-dossier.json"
            rc = g4_review_dossier.main(["--compiler", str(SALUS), "--output", str(out_file)])
            self.assertEqual(rc, 0)
            written = json.loads(out_file.read_text(encoding="utf-8"))
            self.assertEqual(written["technical_prerequisites_status"], "pass")
            self.assertFalse(written["personal_milestone_ready"])
            self.assertFalse(written["clinical_regulatory_ready"])
            self.assertFalse(written["v1_release_ready"])


if __name__ == "__main__":
    argv = [sys.argv[0], *(a for a in sys.argv[1:] if a.startswith("-"))]
    unittest.main(argv=argv)
