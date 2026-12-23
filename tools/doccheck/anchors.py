"""Local Markdown heading anchor integrity check for English and Korean docs.

Reports `broken-anchor` when a local Markdown link (`target.md#anchor` or `#anchor`)
points to a heading slug that does not exist in the target Markdown file.
GitHub line anchors (`#L12`, `#L12-L34`) and external URLs are allowed.
"""

from __future__ import annotations

import re
import unicodedata
from pathlib import Path
from urllib.parse import unquote

SKIP_DIRS = {".git", "build", "node_modules", ".salus-build"}
FENCE_RE = re.compile(r"^\s{0,3}(`{3,}|~{3,})")
HEADING_RE = re.compile(r"^\s{0,3}(#{1,6})\s+(.*?)\s*#*\s*$")
LINK_RE = re.compile(r"(!?\[[^\]]*\]\()([^)\s]+)(\))")
INLINE_CODE_RE = re.compile(r"``[^`]*``|`[^`]+`")
ALLOW_STALE_PATH_RE = re.compile(r"doccheck-allow:\s*stale-path\b")
FLAT_PROTO_RE = re.compile(r"compiler/prototype/([A-Za-z0-9_.-]+\.(?:cpp|hpp|c|h))\b")
HISTORICAL_LINK_PREFIXES = ("docs/prereg/", "docs/adr/", "docs/analysis-", "review/")
HISTORICAL_LINK_FILES = {"docs/anomalies.md", "docs/anomalies.ko.md"}
LINE_ANCHOR_RE = re.compile(r"^L\d+(?:-L\d+)?$")


def github_slug(heading_text: str) -> str:
    s = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", heading_text)
    s = s.replace("`", "").strip().lower()
    out: list[str] = []
    for ch in s:
        if ch in (" ", "-"):
            out.append("-")
        elif ch == "_":
            out.append("_")
        else:
            cat = unicodedata.category(ch)
            if cat[0] in ("L", "M", "N"):
                out.append(ch)
    return "".join(out)


def _extract_slugs(md_path: Path) -> set[str]:
    text = md_path.read_text(encoding="utf-8", errors="replace")
    in_fence = False
    fence_char = ""
    fence_len = 0
    seen: dict[str, int] = {}
    slugs: set[str] = set()
    for line in text.splitlines():
        fm = FENCE_RE.match(line)
        if fm:
            marker = fm.group(1)
            if not in_fence:
                in_fence = True
                fence_char = marker[0]
                fence_len = len(marker)
                continue
            if marker[0] == fence_char and len(marker) >= fence_len:
                in_fence = False
                continue
        if in_fence:
            continue
        hm = HEADING_RE.match(line)
        if hm:
            base = github_slug(hm.group(2).strip())
            count = seen.get(base, 0)
            seen[base] = count + 1
            slugs.add(base if count == 0 else f"{base}-{count}")
    return slugs


def check(root: Path) -> tuple[dict, list[dict]]:
    root = root.resolve()
    md_files: list[Path] = []
    for p in sorted(root.rglob("*.md")):
        rel_parts = p.relative_to(root).parts
        if any(part in SKIP_DIRS for part in rel_parts):
            continue
        md_files.append(p)

    slugs_by_file: dict[Path, set[str]] = {p: _extract_slugs(p) for p in md_files}
    checked_links = 0
    issues: list[dict] = []

    has_proto_dir = (root / "compiler/prototype").is_dir()

    for p in md_files:
        rel_posix = p.relative_to(root).as_posix()
        is_historical = rel_posix in HISTORICAL_LINK_FILES or any(
            rel_posix.startswith(pref) for pref in HISTORICAL_LINK_PREFIXES
        )
        text = p.read_text(encoding="utf-8", errors="replace")
        in_fence = False
        fence_char = ""
        fence_len = 0
        for lineno, line in enumerate(text.splitlines(), 1):
            fm = FENCE_RE.match(line)
            if fm:
                marker = fm.group(1)
                if not in_fence:
                    in_fence = True
                    fence_char = marker[0]
                    fence_len = len(marker)
                    continue
                if marker[0] == fence_char and len(marker) >= fence_len:
                    in_fence = False
                    continue
            if in_fence:
                continue

            allow_stale = bool(ALLOW_STALE_PATH_RE.search(line))
            scan_line = INLINE_CODE_RE.sub("", line)
            reported_targets: set[str] = set()
            for m in LINK_RE.finditer(scan_line):
                href = m.group(2)
                if href.startswith(("http://", "https://", "mailto:", "file://")):
                    continue
                if "#" in href:
                    target_rel, raw_anchor = href.split("#", 1)
                else:
                    target_rel, raw_anchor = href, ""
                if target_rel == "":
                    target_path = p
                else:
                    target_path = (p.parent / target_rel).resolve()
                    if not target_rel.endswith(".md"):
                        if not is_historical and not allow_stale:
                            checked_links += 1
                            if not target_path.exists():
                                issues.append({
                                    "code": "broken-link",
                                    "path": rel_posix,
                                    "line": lineno,
                                    "message": f"link target '{target_rel}' does not exist",
                                })
                                reported_targets.add(target_rel)
                        continue
                    if target_path not in slugs_by_file and not target_path.is_file():
                        checked_links += 1
                        issues.append({
                            "code": "broken-link",
                            "path": rel_posix,
                            "line": lineno,
                            "message": f"link target '{target_rel}' does not exist",
                        })
                        reported_targets.add(target_rel)
                        continue
                if not raw_anchor:
                    continue
                anchor = unquote(raw_anchor)
                if not anchor or LINE_ANCHOR_RE.match(anchor):
                    continue
                if target_path not in slugs_by_file:
                    continue
                checked_links += 1
                if anchor not in slugs_by_file[target_path]:
                    issues.append({
                        "code": "broken-anchor",
                        "path": rel_posix,
                        "line": lineno,
                        "message": f"anchor '#{anchor}' not found in {target_path.relative_to(root).as_posix()}",
                    })

            if has_proto_dir and not is_historical and not allow_stale:
                for fm_proto in FLAT_PROTO_RE.finditer(line):
                    fname = fm_proto.group(1)
                    proto_rel = f"compiler/prototype/{fname}"
                    if (root / proto_rel).exists():
                        continue
                    if any(t.endswith(proto_rel) for t in reported_targets):
                        continue
                    checked_links += 1
                    issues.append({
                        "code": "broken-link",
                        "path": rel_posix,
                        "line": lineno,
                        "message": f"moved or missing path '{proto_rel}' does not exist",
                    })
                    reported_targets.add(proto_rel)

    stats = {"files": len(md_files), "checked": checked_links, "broken": len(issues)}
    return stats, issues
