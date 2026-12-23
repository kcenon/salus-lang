"""Documentation parity, claim-total consistency, and English-doc hygiene checks.

Implemented checks:
- ``claims-total-mismatch``: Ensures spec/claims.{md,ko.md} table counts agree
  with header totals, each other, and active summary docs (README, status, faq).
- ``stale-doc-fact``: Guards active docs against known phantom or outdated
  ground-truth counts/facts computed from the repository.
- ``hangul-in-english-doc``: Ensures English Markdown files that have a ``.ko.md``
  sibling do not retain untranslated Hangul outside explicit allow markers and
  whitelisted roadmap task keys.
"""

from __future__ import annotations

import json
import re
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Dict, List, Optional, Tuple

SKIP_DIRS = {".git", "build", "node_modules", ".salus-build"}
HANGUL_EXCLUDE_PREFIXES = ("review/",)
HANGUL_EXCLUDE_FILES = {"docs/korean-terminology.md"}
ROADMAP_LINE_RE = re.compile(r"//\s*doc:\s*roadmap\(")
ROADMAP_TASK_WHITELIST = ("Class C 제품 적용", "3D 렌더링")

HANGUL_RE = re.compile(r"[\uac00-\ud7af\u1100-\u11ff\u3130-\u318f]")
LANG_SWITCH_RE = re.compile(
    r"^\s*(?:>\s*)?(?:\*\*(?:Language|언어)\*\*:\s*)?\*\*English\*\*\s*\|\s*\[한국어\]"
)
ALLOW_HANGUL_RE = re.compile(r"doccheck-allow:\s*hangul\b")
ALLOW_HANGUL_START = "<!-- doccheck-allow-start: hangul -->"
ALLOW_HANGUL_END = "<!-- doccheck-allow-end: hangul -->"
ALLOW_CLAIMS_TOTAL_RE = re.compile(r"doccheck-allow:\s*claims-total\b")
ALLOW_STALE_FACT_RE = re.compile(r"doccheck-allow:\s*stale-fact\b")

CLAIM_ROW_RE = re.compile(r"^\|\s*CL-\d+\s*\|")
ACTIVE_SUMMARY_DOCS = (
    "README.md",
    "README.ko.md",
    "docs/guide/status.md",
    "docs/guide/status.ko.md",
    "docs/guide/faq.md",
    "docs/guide/faq.ko.md",
)
ABI_DOCS = (
    "CLAUDE.md",
    "README.md",
    "README.ko.md",
    "docs/README.md",
    "docs/README.ko.md",
    "docs/04-dual-execution.md",
    "docs/04-dual-execution.ko.md",
    "docs/architecture.md",
    "docs/architecture.ko.md",
    "docs/runtime/kcenon-runtime-abi.md",
    "docs/runtime/kcenon-runtime-abi.ko.md",
    "docs/guide/status.md",
    "docs/guide/status.ko.md",
    "docs/guide/stdlib.md",
    "docs/guide/stdlib.ko.md",
    "docs/guide/faq.md",
    "docs/guide/faq.ko.md",
)
UCUM_DOCS = (
    "spec/diagnostics.md",
    "spec/diagnostics.ko.md",
    "docs/guide/safety.md",
    "docs/guide/safety.ko.md",
    "docs/guide/cheatsheet.md",
    "docs/guide/cheatsheet.ko.md",
    "docs/guide/status.md",
    "docs/guide/status.ko.md",
)

EN_FWD_RE = re.compile(
    r"\b(\d+)\s*(?:are\s+)?[`\"*]*Evidenced[`\"*]*"
    r"[^\n]*?\b(\d+)\s*(?:are\s+)?[`\"*]*Tested[`\"*]*"
    r"[^\n]*?\b(\d+)\s*(?:remain\s+)?[`\"*]*Design only[`\"*]*"
)
EN_REV_RE = re.compile(
    r"[`\"*]*(\d+)(?:/\d+)?[`\"*]*\s+claims?\s+remain\s+[`\"*]*Design only[`\"*]*"
    r"[^\n]*?[`\"*]*(\d+)[`\"*]*\s+[`\"*]*Evidenced[`\"*]*"
    r"[^\n]*?[`\"*]*(\d+)[`\"*]*\s+[`\"*]*Tested[`\"*]*"
)
KO_EVIDENCED_RE = re.compile(
    r"(?:(\d+)\s*건\s*[`\"'*\s]*(?:증거\s*확보|증거\s*있음)"
    r"|(?:증거\s*확보|증거\s*있음)(?:\([^)]*\))?[`\"'*]*(?:\s*상태(?:가|는|로))?\s*(\d+)\s*건)"
)
KO_TESTED_RE = re.compile(
    r"(?:(\d+)\s*건\s*[`\"'*\s]*시험함"
    r"|시험함(?:\([^)]*\))?[`\"'*]*(?:\s*상태(?:가|는)|\s*이|\s*은)?\s*(\d+)\s*건)"
)
KO_DESIGN_RE = re.compile(
    r"(?:(\d+)\s*건(?:은|이|\s)*[`\"'*\s]*설계만"
    r"|설계만(?:\([^)]*\))?[`\"'*]*(?:\s*상태(?:로|입니다)?|\s*유지)?\s*(\d+)\s*건)"
)
KO_TOTAL_RE = re.compile(
    r"(?:전체|Claim(?:\s*Ledger)?|보장\s*항목(?:\(Claim\))?)\s*(\d+)\s*(?:건|개)\s*(?:중|항목)"
    r"|(\d+)\s*개\s*Claim\s*중"
)
EN_TOTAL_ITEMS_RE = re.compile(r"\b(\d+)\s+(?:items|claims|claim statements)\b")
HISTORICAL_SNAPSHOT_RE = re.compile(
    r"(?:Historical snapshot as of|당시 기준 스냅샷|2026-11-\d{2}\s+(?:snapshot|기준))"
)
SAFETY_CLASS_B_RE = re.compile(r"^\s*#!\[safety_class\(\s*B\s*\)\]", re.M)
WORD_COUNTS = {
    "one": 1,
    "two": 2,
    "three": 3,
    "four": 4,
    "five": 5,
    "six": 6,
    "seven": 7,
    "eight": 8,
    "nine": 9,
    "ten": 10,
    "eleven": 11,
    "twelve": 12,
}
COUNT_TOKEN_EN = r"\d+|one|two|three|four|five|six|seven|eight|nine|ten|eleven|twelve"


def _parse_count_token(tok: str) -> int:
    low = tok.lower()
    return WORD_COUNTS[low] if low in WORD_COUNTS else int(low)


ABI_HEADER_COUNT_EN_RE = re.compile(
    rf"\b({COUNT_TOKEN_EN})\s+(?:(?:flat|exception-free|zero-exception)\s+)*"
    rf"(?:(?:`?extern\s+\"C\"`?\s+(?:ABI\s+)?|(?:C\s+)?)ABI\s+|`?extern\s+\"C\"`?\s+)headers\b",
    re.IGNORECASE,
)
ABI_HEADER_COUNT_KO_RE = re.compile(
    r"\b(\d+)(?:개(?:의)?|종)\s*(?:(?:flat\s+)?(?:`?extern\s+\"C\"`?\s+)?(?:C\s+)?ABI\s+헤더|`?extern\s+\"C\"`?\s+헤더)"
)
RUNTIME_CPP_COUNT_EN_RE = re.compile(
    r"`?(\d+)`?\s+C\+\+20\s+(?:runtime\s+core\s+(?:`?\.cpp`?\s+(?:files|sources)|sources)|`?\.cpp`?\s+runtime\s+core\s+files)\b"
)
RUNTIME_CPP_COUNT_KO_RE = re.compile(
    r"C\+\+20\s+(?:런타임\s+코어\s+)?(?:`?\.cpp`?|소스)\s+(\d+)개"
)
STDLIB_MODULE_COUNT_EN_RES = (
    re.compile(r"\b(\d+)\s+(?:standard\s+library|`stdlib/salus/`)\s+modules\b"),
    re.compile(r"`stdlib/salus/`\s+(?:spans\s+|\()\*{0,2}(\d+)\s+modules\b"),
)
STDLIB_MODULE_COUNT_KO_RES = (
    re.compile(r"\b(\d+)개(?:의)?\s*(?:표준(?:\s+라이브러리)?\s+모듈|`stdlib/salus/`\s+모듈)"),
    re.compile(r"`stdlib/salus/`(?:의)?\s*\*{0,2}(\d+)개\s+(?:표준\s+)?모듈"),
)
UCUM_ATOM_COUNT_EN_RE = re.compile(
    r"\b(\d+)\s+(?:curated\s+(?:UCUM\s+|unit\s+)?atoms?|canonical\s+units?)\b",
    re.IGNORECASE,
)
UCUM_ATOM_COUNT_KO_RE = re.compile(
    r"(?:정규\s*단위|임상[·\s]*표준\s*단위\s*원자|지원\s*단위)\D{0,10}(\d+)\s*(?:개|종)"
)
SVG_STDLIB_EN_RES = (
    re.compile(r"\b(\d+)\s+(?:Standard\s+Library\s+Modules|stdlib\s+modules)\b"),
    re.compile(r"stdlib/salus/\s+[—-]\s+(\d+)\s+Modules\b"),
)
SVG_STDLIB_KO_RES = (
    re.compile(r"\b(\d+)개\s+표준\s+라이브러리\s+모듈"),
    re.compile(r"stdlib/salus/\s+[—-]\s+(\d+)개\s+모듈"),
)
SVG_ABI_EN_RE = re.compile(
    rf"\b({COUNT_TOKEN_EN})\s+(?:(?:zero-exception|exception-free)\s+(?:C\s+ABI\s+)?|C\s+ABI\s+)headers\b",
    re.IGNORECASE,
)
SVG_ABI_KO_RES = (
    re.compile(r"예외\s*없는\s*(\d+)종\s*(?:C\s+ABI\s+)?헤더"),
    re.compile(r"\b(\d+)(?:개|종)\s*C\s+ABI\s+헤더"),
)
SVG_KCENON_EN_RES = (
    re.compile(rf"\b(?:all\s+)?({COUNT_TOKEN_EN})\s+kcenon\s+(?:ecosystem\s+systems|repos)\b", re.IGNORECASE),
    re.compile(r"\bBridges\s+(\d+)\s+repos\b"),
    re.compile(r"--backend\s+kcenon,\s*(\d+)\s+repos\b"),
)
SVG_KCENON_KO_RE = re.compile(r"\b(\d+)개\s*(?:kcenon\s+생태계\s+시스템|저장소)")
SVG_EVIDENCED_EN_RE = re.compile(r"\b(\d+)\s+Evidenced\b")
SVG_EVIDENCED_KO_RE = re.compile(r"(?:증거(?:\s*확보)?\s*(\d+)|(\d+)건\s*(?:검증|증거))")


def _count_ucum_atoms(root: Path) -> int:
    units = root / "compiler/prototype/frontend/units.cpp"
    if not units.is_file():
        return 0
    m = re.search(
        r"std::array<\s*Atom\s*,\s*(\d+)\s*>\s*kAtoms",
        units.read_text(encoding="utf-8", errors="replace"),
    )
    return int(m.group(1)) if m else 0


def _count_kcenon_repos(root: Path) -> int:
    eco = root / "runtime/adapters/kcenon_ecosystem.json"
    if not eco.is_file():
        return 0
    try:
        data = json.loads(eco.read_text(encoding="utf-8", errors="replace"))
    except json.JSONDecodeError:
        return 0
    repos = data.get("repositories") if isinstance(data, dict) else None
    return len(repos) if isinstance(repos, dict) else 0


def _count_makefile_rt_sources(root: Path) -> int:
    makefile = root / "compiler/prototype/Makefile"
    if not makefile.is_file():
        return 0
    lines = makefile.read_text(encoding="utf-8", errors="replace").splitlines()
    collecting = False
    tokens: List[str] = []
    for raw in lines:
        if not collecting:
            m = re.match(r"^\s*RT_SOURCES\s*:?=\s*(.*)$", raw)
            if not m:
                continue
            rest = m.group(1)
            collecting = True
        else:
            rest = raw
        continued = rest.rstrip().endswith("\\")
        chunk = rest.rstrip()[:-1] if continued else rest
        tokens.extend(chunk.split())
        if not continued:
            break
    return sum(1 for tok in tokens if tok.endswith(".cpp"))


def _issue(code: str, path: str, line: int, message: str) -> dict:
    return {"code": code, "path": path, "line": line, "message": message}


def _classify_status(cell: str, korean: bool) -> Optional[str]:
    text = cell.strip()
    if korean:
        if text.startswith(("증거 확보", "증거 있음")):
            return "evidenced"
        if text.startswith("시험함"):
            return "tested"
        if text.startswith("설계만"):
            return "design_only"
        return None
    if text.startswith("Evidenced"):
        return "evidenced"
    if text.startswith("Tested"):
        return "tested"
    if text.startswith("Design only"):
        return "design_only"
    return None


def _parse_claims_registry(
    path: Path, korean: bool
) -> Tuple[Optional[Dict[str, int]], List[Tuple[int, str]]]:
    """Parse claim status counts and header lines from a claims registry file."""
    if not path.is_file():
        return None, []
    lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
    counts = {"total": 0, "evidenced": 0, "tested": 0, "design_only": 0}
    header_lines: List[Tuple[int, str]] = []
    seen_table = False
    for lineno, line in enumerate(lines, 1):
        stripped = line.strip()
        if not seen_table:
            if CLAIM_ROW_RE.match(stripped) or stripped.startswith("| ID |"):
                seen_table = True
            else:
                header_lines.append((lineno, line))
        if not CLAIM_ROW_RE.match(stripped):
            continue
        cells = [c.strip() for c in stripped.strip("|").split("|")]
        if len(cells) < 7:
            continue
        kind = _classify_status(cells[6], korean=korean)
        counts["total"] += 1
        if kind:
            counts[kind] += 1
    if counts["total"] == 0:
        return None, header_lines
    return counts, header_lines


def _first_group(match: Optional[re.Match]) -> Optional[int]:
    if not match:
        return None
    for grp in match.groups():
        if grp is not None:
            return int(grp)
    return None


def _extract_breakdown(line: str, korean: bool) -> Optional[Tuple[Optional[int], int, int, int]]:
    """Extract (optional total, evidenced, tested, design_only) from prose if present."""
    if korean:
        if not (("증거 확보" in line or "증거 있음" in line) and "시험함" in line and "설계만" in line):
            return None
        ev = _first_group(KO_EVIDENCED_RE.search(line))
        te = _first_group(KO_TESTED_RE.search(line))
        do = _first_group(KO_DESIGN_RE.search(line))
        if ev is None or te is None or do is None:
            return None
        tot = _first_group(KO_TOTAL_RE.search(line))
        return tot, ev, te, do

    m_fwd = EN_FWD_RE.search(line)
    if m_fwd:
        ev, te, do = (int(m_fwd.group(1)), int(m_fwd.group(2)), int(m_fwd.group(3)))
        tot = _first_group(EN_TOTAL_ITEMS_RE.search(line))
        return tot, ev, te, do

    m_rev = EN_REV_RE.search(line)
    if m_rev:
        do, ev, te = (int(m_rev.group(1)), int(m_rev.group(2)), int(m_rev.group(3)))
        tot_match = re.search(r"\b\d+/(\d+)\b", m_rev.group(0))
        tot = int(tot_match.group(1)) if tot_match else None
        return tot, ev, te, do
    return None


def _verify_breakdown_lines(
    rel: str,
    indexed_lines: List[Tuple[int, str]],
    expected: Dict[str, int],
    korean: bool,
    issues: List[dict],
) -> None:
    exp_tuple = (expected["evidenced"], expected["tested"], expected["design_only"])
    for lineno, line in indexed_lines:
        if ALLOW_CLAIMS_TOTAL_RE.search(line) or HISTORICAL_SNAPSHOT_RE.search(line):
            continue
        parsed = _extract_breakdown(line, korean=korean)
        if parsed is None:
            continue
        tot, ev, te, do = parsed
        if (ev, te, do) != exp_tuple or (tot is not None and tot != expected["total"]):
            reported = f"{ev} evidenced / {te} tested / {do} design_only"
            if tot is not None:
                reported = f"{tot} total ({reported})"
            issues.append(
                _issue(
                    "claims-total-mismatch",
                    rel,
                    lineno,
                    f"claims summary reports {reported}, expected {expected['total']} total "
                    f"({expected['evidenced']} evidenced / {expected['tested']} tested / "
                    f"{expected['design_only']} design_only)",
                )
            )


def _check_claims_totals(
    root: Path, issues: List[dict]
) -> Tuple[int, Optional[Dict[str, int]]]:
    checked = 0
    en_rel = "spec/claims.md"
    ko_rel = "spec/claims.ko.md"
    en_counts, en_header = _parse_claims_registry(root / en_rel, korean=False)
    ko_counts, ko_header = _parse_claims_registry(root / ko_rel, korean=True)

    if en_counts is not None:
        checked += 1
        _verify_breakdown_lines(en_rel, en_header, en_counts, korean=False, issues=issues)
    if ko_counts is not None:
        checked += 1
        _verify_breakdown_lines(ko_rel, ko_header, ko_counts, korean=True, issues=issues)

    if en_counts is not None and ko_counts is not None:
        en_vec = (en_counts["total"], en_counts["evidenced"], en_counts["tested"], en_counts["design_only"])
        ko_vec = (ko_counts["total"], ko_counts["evidenced"], ko_counts["tested"], ko_counts["design_only"])
        if en_vec != ko_vec:
            issues.append(
                _issue(
                    "claims-total-mismatch",
                    ko_rel,
                    1,
                    f"spec/claims.ko.md table counts {ko_vec} do not match spec/claims.md {en_vec}",
                )
            )

    if en_counts is None:
        return checked, None

    for rel in ACTIVE_SUMMARY_DOCS:
        p = root / rel
        if not p.is_file():
            continue
        checked += 1
        lines = list(enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1))
        _verify_breakdown_lines(rel, lines, en_counts, korean=rel.endswith(".ko.md"), issues=issues)
    return checked, en_counts


def _check_svg_diagrams(
    root: Path,
    issues: List[dict],
    stdlib_total: int,
    abi_count: int,
    kcenon_repos: int,
    en_claims: Optional[Dict[str, int]],
) -> int:
    diag_dir = root / "docs/images/diagrams"
    if not diag_dir.is_dir():
        return 0
    checks = 0
    for p in sorted(diag_dir.glob("*.svg")):
        checks += 1
        rel = p.relative_to(root).as_posix()
        try:
            ET.parse(p)
        except ET.ParseError as exc:
            issues.append(_issue("invalid-svg-xml", rel, 1, f"invalid SVG XML: {exc}"))
            continue
        is_ko = p.name.endswith(".ko.svg")
        for lineno, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            if ALLOW_STALE_FACT_RE.search(line):
                continue
            if stdlib_total > 0:
                for pat in SVG_STDLIB_KO_RES if is_ko else SVG_STDLIB_EN_RES:
                    for m in pat.finditer(line):
                        stated = int(m.group(1))
                        if stated != stdlib_total:
                            issues.append(
                                _issue(
                                    "stale-doc-fact",
                                    rel,
                                    lineno,
                                    f"SVG stated {stated} stdlib modules, actual is {stdlib_total}",
                                )
                            )
            if abi_count > 0:
                abi_pats = SVG_ABI_KO_RES if is_ko else (SVG_ABI_EN_RE,)
                for pat in abi_pats:
                    for m in pat.finditer(line):
                        stated = _parse_count_token(m.group(1))
                        if stated != abi_count:
                            issues.append(
                                _issue(
                                    "stale-doc-fact",
                                    rel,
                                    lineno,
                                    f"SVG stated {stated} C ABI headers, actual is {abi_count}",
                                )
                            )
            if kcenon_repos > 0:
                kc_pats = (SVG_KCENON_KO_RE,) if is_ko else SVG_KCENON_EN_RES
                for pat in kc_pats:
                    for m in pat.finditer(line):
                        stated = _parse_count_token(m.group(1))
                        if stated != kcenon_repos:
                            issues.append(
                                _issue(
                                    "stale-doc-fact",
                                    rel,
                                    lineno,
                                    f"SVG stated {stated} kcenon repos, actual is {kcenon_repos}",
                                )
                            )
            if en_claims is not None and p.name in (
                "system-overview-layers.svg",
                "system-overview-layers.ko.svg",
            ):
                ev_pat = SVG_EVIDENCED_KO_RE if is_ko else SVG_EVIDENCED_EN_RE
                for m in ev_pat.finditer(line):
                    tok = m.group(1) if m.group(1) is not None else m.group(2)
                    stated = int(tok)
                    if stated != en_claims["evidenced"]:
                        issues.append(
                            _issue(
                                "stale-doc-fact",
                                rel,
                                lineno,
                                f"SVG stated {stated} Evidenced claims, actual is {en_claims['evidenced']}",
                            )
                        )
    return checks


def _check_stale_facts(
    root: Path, issues: List[dict], en_claims: Optional[Dict[str, int]] = None
) -> int:
    checks = 0
    for rel in ("docs/tui-architecture.md", "docs/tui-architecture.ko.md"):
        p = root / rel
        if not p.is_file():
            continue
        checks += 1
        for lineno, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            if not ALLOW_STALE_FACT_RE.search(line) and "Windows Console API" in line:
                issues.append(
                    _issue("stale-doc-fact", rel, lineno,
                           "phantom Windows Console API reference in POSIX-only TUI doc")
                )

    for rel in ("docs/07-regulatory.md", "docs/07-regulatory.ko.md"):
        p = root / rel
        if not p.is_file():
            continue
        checks += 1
        for lineno, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            if not ALLOW_STALE_FACT_RE.search(line) and re.search(r"\b0\.20\.0\b", line):
                issues.append(
                    _issue("stale-doc-fact", rel, lineno, "phantom version 0.20.0 in regulatory doc")
                )

    for rel in ("SECURITY.md", "SECURITY.ko.md"):
        p = root / rel
        if not p.is_file():
            continue
        checks += 1
        for lineno, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            if not ALLOW_STALE_FACT_RE.search(line) and "salus_sbom_provenance.py" in line:
                issues.append(
                    _issue("stale-doc-fact", rel, lineno,
                           "retired script salus_sbom_provenance.py referenced in security policy")
                )

    stdlib_dir = root / "stdlib/salus"
    class_b_count = 0
    stdlib_total = 0
    if stdlib_dir.is_dir():
        sal_files = sorted(stdlib_dir.glob("*.sal"))
        stdlib_total = len(sal_files)
        class_b_count = sum(
            1 for f in sal_files
            if SAFETY_CLASS_B_RE.search(f.read_text(encoding="utf-8", errors="replace"))
        )

    for rel in ("docs/safety-manual.md", "docs/safety-manual.ko.md"):
        p = root / rel
        if not p.is_file():
            continue
        checks += 1
        for lineno, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            if ALLOW_STALE_FACT_RE.search(line):
                continue
            if stdlib_total > 0 and (class_b_count, stdlib_total) != (22, 23) and re.search(r"\b22/23\b", line):
                issues.append(
                    _issue("stale-doc-fact", rel, lineno,
                           f"stale stdlib Class B ratio 22/23; actual is {class_b_count}/{stdlib_total}")
                )
            if re.search(r"\b0\.1\.6\b", line):
                issues.append(
                    _issue("stale-doc-fact", rel, lineno,
                           "hardcoded stale tool_version 0.1.6; qualification kit reads VERSION")
                )

    abi_dir = root / "runtime/abi"
    abi_headers = sorted(abi_dir.glob("salus_rt_*.h")) if abi_dir.is_dir() else []
    abi_count = len(abi_headers)
    rt_cpp_count = _count_makefile_rt_sources(root)
    if abi_count > 0 or rt_cpp_count > 0 or stdlib_total > 0:
        for rel in ABI_DOCS:
            p = root / rel
            if not p.is_file():
                continue
            checks += 1
            is_ko = rel.endswith(".ko.md")
            abi_pattern = ABI_HEADER_COUNT_KO_RE if is_ko else ABI_HEADER_COUNT_EN_RE
            rt_pattern = RUNTIME_CPP_COUNT_KO_RE if is_ko else RUNTIME_CPP_COUNT_EN_RE
            stdlib_patterns = STDLIB_MODULE_COUNT_KO_RES if is_ko else STDLIB_MODULE_COUNT_EN_RES
            for lineno, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                if ALLOW_STALE_FACT_RE.search(line):
                    continue
                if abi_count > 0:
                    for m in abi_pattern.finditer(line):
                        stated = _parse_count_token(m.group(1))
                        if stated != abi_count:
                            issues.append(
                                _issue("stale-doc-fact", rel, lineno,
                                       f"stated {stated} C ABI headers, actual runtime/abi/salus_rt_*.h count is {abi_count}")
                            )
                if rt_cpp_count > 0:
                    for m in rt_pattern.finditer(line):
                        stated = int(m.group(1))
                        if stated != rt_cpp_count:
                            issues.append(
                                _issue("stale-doc-fact", rel, lineno,
                                       f"stated {stated} C++20 runtime core sources, actual RT_SOURCES .cpp count is {rt_cpp_count}")
                            )
                if stdlib_total > 0:
                    for spat in stdlib_patterns:
                        for m in spat.finditer(line):
                            stated = int(m.group(1))
                            if stated != stdlib_total:
                                issues.append(
                                    _issue("stale-doc-fact", rel, lineno,
                                           f"stated {stated} stdlib modules, actual stdlib/salus/*.sal count is {stdlib_total}")
                                )

    ucum_atoms = _count_ucum_atoms(root)
    if ucum_atoms > 0:
        for rel in UCUM_DOCS:
            p = root / rel
            if not p.is_file():
                continue
            checks += 1
            pat = UCUM_ATOM_COUNT_KO_RE if rel.endswith(".ko.md") else UCUM_ATOM_COUNT_EN_RE
            for lineno, line in enumerate(p.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                if ALLOW_STALE_FACT_RE.search(line):
                    continue
                for m in pat.finditer(line):
                    stated = int(m.group(1))
                    if stated != ucum_atoms:
                        issues.append(
                            _issue(
                                "stale-doc-fact",
                                rel,
                                lineno,
                                f"stated {stated} UCUM unit atoms, actual kAtoms count in units.cpp is {ucum_atoms}",
                            )
                        )

    kcenon_repos = _count_kcenon_repos(root)
    checks += _check_svg_diagrams(root, issues, stdlib_total, abi_count, kcenon_repos, en_claims)
    return checks


def _check_hangul_in_english_docs(root: Path, issues: List[dict]) -> int:
    checked = 0
    for path in sorted(root.rglob("*.md")):
        rel = path.relative_to(root).as_posix()
        rel_parts = Path(rel).parts
        if any(part in SKIP_DIRS for part in rel_parts):
            continue
        if rel.endswith(".ko.md"):
            continue
        if rel in HANGUL_EXCLUDE_FILES or any(rel.startswith(pref) for pref in HANGUL_EXCLUDE_PREFIXES):
            continue
        ko_sibling = path.with_name(f"{path.stem}.ko.md")
        if not ko_sibling.is_file():
            continue

        checked += 1
        allow_block = False
        prev_allow = False
        for lineno, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
            has_inline_allow = bool(ALLOW_HANGUL_RE.search(line))
            if ALLOW_HANGUL_START in line:
                allow_block = True
                prev_allow = False
                continue
            if ALLOW_HANGUL_END in line:
                allow_block = False
                prev_allow = False
                continue
            if allow_block or has_inline_allow or prev_allow or LANG_SWITCH_RE.match(line):
                prev_allow = has_inline_allow
                continue
            prev_allow = has_inline_allow

            candidate = line
            if ROADMAP_LINE_RE.search(candidate):
                for task_key in ROADMAP_TASK_WHITELIST:
                    candidate = candidate.replace(task_key, "")
            if HANGUL_RE.search(candidate):
                issues.append(
                    _issue("hangul-in-english-doc", rel, lineno,
                           "untranslated Hangul in English doc with .ko.md sibling "
                           "(translate or mark with doccheck-allow: hangul)")
                )
    return checked


def check(root: Path) -> Tuple[dict, List[dict]]:
    """Run all parity, claims-total, stale-fact, and EN Hangul checks under root."""
    root = Path(root)
    issues: List[dict] = []
    claims_checked, en_claims = _check_claims_totals(root, issues)
    stale_checks = _check_stale_facts(root, issues, en_claims=en_claims)
    checked_en_docs = _check_hangul_in_english_docs(root, issues)
    stats = {
        "checked_en_docs": checked_en_docs,
        "claims_checked": claims_checked,
        "stale_checks": stale_checks,
        "violations": len(issues),
    }
    return stats, issues
