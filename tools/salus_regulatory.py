#!/usr/bin/env python3
"""Stage 7-A: #65 (#![safety_class(A|B)] profile & dependency direction),
#106 (unsafe inventory & justification audit), #68 (requirement-to-MIR coverage traceability matrix)."""

import re
from pathlib import Path

CLASS_RANK = {"A": 1, "B": 2, "C": 3}
SAFETY_CLASS_RE = re.compile(r"#!\[safety_class\(([ABC])\)\]")
MODULE_RE = re.compile(r"^\s*module\s+([A-Za-z0-9_.]+)\s*;")
IMPORT_RE = re.compile(r"^\s*import\s+([A-Za-z0-9_.]+)")
UNSAFE_RE = re.compile(r"\bunsafe\s*\{")
SAFETY_REASON_RE = re.compile(r'#\[safety\("([^"]+)"\)\]')
UNWRAP_PANIC_RE = re.compile(r"\.(?:unwrap|expect)\s*\(|\bpanic\s*\(")
REQ_RE = re.compile(r'#\[(?:req|risk_control)\("([^"]+)"')
VERIFIES_RE = re.compile(r'#\[verifies\(([^)]+)\)\]')
FN_RE = re.compile(r"^\s*(?:export\s+)?(?:async\s+)?fn\s+([A-Za-z_][A-Za-z0-9_]*)")


def check_safety_profiles(files: list[Path]) -> list[str]:
    """#65: Enforce Class A/B rules and module import direction (CL-13)."""
    errors: list[str] = []
    mod_class: dict[str, str] = {}
    parsed: list[tuple[Path, str, str, list[str]]] = []

    for f in files:
        lines = f.read_text(encoding="utf-8").splitlines()
        cls = "A"
        mod = f.stem
        for line in lines:
            cm = SAFETY_CLASS_RE.search(line)
            if cm:
                cls = cm.group(1)
            mm = MODULE_RE.match(line)
            if mm:
                mod = mm.group(1)
        mod_class[mod] = cls
        parsed.append((f, mod, cls, lines))

    for f, mod, cls, lines in parsed:
        for idx, line in enumerate(lines, start=1):
            im = IMPORT_RE.match(line)
            if im:
                target = im.group(1)
                if target in mod_class and CLASS_RANK[mod_class[target]] < CLASS_RANK[cls]:
                    errors.append(
                        f"{f}:{idx}: [E_PROFILE] Class {cls} module '{mod}' cannot import lower Class "
                        f"{mod_class[target]} module '{target}' (CL-13)"
                    )
            if cls in ("B", "C") and UNWRAP_PANIC_RE.search(line):
                errors.append(
                    f"{f}:{idx}: [E_PROFILE] Class {cls} forbids unwrap/expect/explicit panic"
                )
    return errors


def audit_unsafe_inventory(files: list[Path]) -> tuple[list[dict], list[str]]:
    """#106: Collect all unsafe blocks and verify #[safety("...")] justification (CL-42)."""
    inventory: list[dict] = []
    violations: list[str] = []
    for f in files:
        lines = f.read_text(encoding="utf-8").splitlines()
        for idx, line in enumerate(lines, start=1):
            if UNSAFE_RE.search(line):
                window = "\n".join(lines[max(0, idx - 3):idx])
                m = SAFETY_REASON_RE.search(window)
                if not m or not m.group(1).strip():
                    violations.append(f"{f}:{idx}: [E_UNSAFE_AUDIT] missing #[safety(\"...\")] justification")
                else:
                    inventory.append({"file": str(f), "line": idx, "justification": m.group(1).strip()})
    return inventory, violations


def build_coverage_traceability_matrix(files: list[Path], mir_hits: dict[str, dict[str, int]]) -> list[dict]:
    """#68: Link #[req]/#[risk_control] IDs to #[verifies] tests and MIR decision coverage."""
    req_impls: dict[str, list[str]] = {}
    req_tests: dict[str, list[str]] = {}

    for f in files:
        lines = f.read_text(encoding="utf-8").splitlines()
        pending_reqs: list[str] = []
        pending_verifies: list[str] = []
        for line in lines:
            for rm in REQ_RE.finditer(line):
                pending_reqs.append(rm.group(1))
            vm = VERIFIES_RE.search(line)
            if vm:
                pending_verifies.extend(re.findall(r'"([^"]+)"', vm.group(1)))
            fm = FN_RE.match(line)
            if fm:
                fn_name = fm.group(1)
                for rid in pending_reqs:
                    req_impls.setdefault(rid, []).append(fn_name)
                for vid in pending_verifies:
                    req_tests.setdefault(vid, []).append(fn_name)
                pending_reqs.clear()
                pending_verifies.clear()

    matrix = []
    for rid in sorted(set(req_impls) | set(req_tests)):
        impls = req_impls.get(rid, [])
        tests = req_tests.get(rid, [])
        covered = sum(mir_hits.get(fn, {}).get("covered", 0) for fn in impls)
        total = sum(mir_hits.get(fn, {}).get("total", 0) for fn in impls)
        pct = round((covered / total) * 100.0, 1) if total > 0 else 0.0
        matrix.append({
            "id": rid,
            "implementations": impls,
            "tests": tests,
            "mir_decision_covered": covered,
            "mir_decision_total": total,
            "mir_decision_pct": pct,
            "complete": bool(impls and tests and total > 0 and covered == total),
        })
    return matrix
