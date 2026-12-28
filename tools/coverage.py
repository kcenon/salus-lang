#!/usr/bin/env python3
"""처리계 C++ 소스의 줄·분기 커버리지(층 1)를 잰다.

clang의 소스 기반 계측(-fprofile-instr-generate -fcoverage-mapping)으로 처리계를 전용 빌드 디렉터리에 빌드하고, 고른
시험 묶음을 그 실행 파일로 돌린 뒤 llvm-profdata·llvm-cov로 파일별 줄·분기 수를 모은다. 묶음 하나라도 실패하면 수치를
내지 않는다(실패한 시험의 커버리지는 근거로 쓰지 않는다). 측정 정의와 기준선은 docs/prereg/toolchain-quality.md에 있다.

    python3 -B tools/coverage.py                        # 기본 묶음
    python3 -B tools/coverage.py --with-cli             # tests/prototype/test_cli.py까지(느리다)
    python3 -B tools/coverage.py --json review/quality/coverage.json
    python3 -B tools/coverage.py --compare 이전.json    # 수치가 같은지 대조

종료 코드: 0 측정 완료, 1 시험 묶음 실패·시간 초과 또는 --compare 불일치, 2 도구·환경 문제(도구 없음, 빌드 실패 등).
tools/verify.py의 단계가 아닌 별도 명령이다.
"""
import argparse
from datetime import date
import json
import os
import platform
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import suite_runner  # noqa: E402

ROOT = suite_runner.ROOT
PROTO_REL = "compiler/prototype"
PROTO = ROOT / PROTO_REL
DEFAULT_BUILD = "build-coverage"   # compiler/prototype/.gitignore의 /build-*/에 든다
COVERAGE_FLAGS = "-O0 -fprofile-instr-generate -fcoverage-mapping"
RT_COVERAGE_FLAGS = "-O0 -fPIC -fprofile-instr-generate -fcoverage-mapping"
STAMP = "coverage-flags.txt"
DEFAULT_SUITES = (
    "unit", "golden", "diagnostics", "cli-contract", "declarative-sal-runner",
    "examples", "claims", "g2-engines", "g2-parity",
)
SLOW_SUITES = (
    "cli",
    "cli-modules-fmt",
    "cli-repl",
    "cli-repl-native",
    "cli-debug-reload",
    "cli-record-interrupted",
    "cli-lang-core",
    "cli-record-revision",
    "cli-record-resume",
)
SUITE_TIMEOUT = {name: 3600 for name in SLOW_SUITES}
DEFAULT_TIMEOUT = 1800
SCHEMA = 1
# 도구를 PATH·xcrun에서 찾지 못했을 때 볼 경로다(macOS 명령줄 도구, Xcode, 리눅스 배포판의 llvm 패키지).
KNOWN_TOOL_DIRS = ("/Library/Developer/CommandLineTools/usr/bin",
                   "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin",
                   "/usr/lib/llvm/bin", "/usr/local/opt/llvm/bin", "/opt/homebrew/opt/llvm/bin")
# 계측 빌드에 들었지만 측정 대상으로 세지 않는 파일과 사유다. 수치는 not_measured에 따로 남기고 합계에서 뺀다.
# RT_SOURCES는 libsalus_rt_cov.a(SALUS_RT_COVERAGE=1)로 계측되어 네이티브 시험 실행이 모두 합산된다.
NOT_MEASURED = {}
# 처리계 실행 파일과 네이티브 런타임 양쪽에 들어가는 파일에 붙이는 설명이다.
SHARED_NOTE = "처리계 실행 파일과 계측 네이티브 런타임(libsalus_rt_cov.a) 양쪽 실행을 함께 집계했다"
RUNTIME_ONLY = ("네이티브 런타임 전용 소스다. Makefile이 rt-*.o를 -O2 고정 플래그로 빌드해 계측 플래그가 닿지 않고, "
                "생성된 네이티브 프로그램 안에서 실행된다")
NO_REGIONS = "실행 코드 영역이 없다(선언·상수만 있거나, 이 빌드에서 쓰는 곳이 없어 코드가 생기지 않았다)"
UNLISTED = "Makefile의 SOURCES·RT_SOURCES에 없는 파일이다"
C99_SHIMS = (
    "stdlib/salus/framing_shim.c",
    "stdlib/salus/observability_shim.c",
    "stdlib/salus/pacs_bridge_shim.c",
    "stdlib/salus/tls_http_shim.c",
    "stdlib/salus/sqlite_shim.c",
)
SHIM_HARNESS = "tests/prototype/shim_sanitizer_harness.c"
SHIM_COV_FLAGS = ("-std=c99", "-O1", "-g", "-fprofile-instr-generate", "-fcoverage-mapping")


class Infra(Exception):
    """도구·환경 문제(종료 코드 2)."""


# ---------------------------------------------------------------- 도구 찾기

def find_tool(name, env_var, which=shutil.which, run=subprocess.run, dirs=KNOWN_TOOL_DIRS):
    """환경 변수 → PATH → xcrun -f → 알려진 경로 순으로 찾는다. 없으면 None."""
    configured = os.environ.get(env_var)
    if configured:
        return configured if os.access(configured, os.X_OK) else None
    found = which(name)
    if found:
        return found
    if which("xcrun"):
        try:
            # 샌드박스에서는 xcrun이 캐시 파일 오류를 표준 오류에 함께 낸다. 표준 출력의 경로만 쓴다.
            probe = run(["xcrun", "-f", name], capture_output=True, text=True, timeout=30)
            path = probe.stdout.strip()
            if probe.returncode == 0 and path and os.access(path, os.X_OK):
                return path
        except (OSError, subprocess.SubprocessError):
            pass
    for folder in dirs:
        path = os.path.join(folder, name)
        if os.access(path, os.X_OK):
            return path
    return None


def first_line(argv):
    try:
        out = subprocess.run(argv, capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.SubprocessError):
        return None
    lines = [line.strip() for line in (out.stdout + out.stderr).splitlines() if line.strip()]
    return lines[0] if lines else None


def find_openssl_flags():
    """OpenSSL 헤더/라이브러리 컴파일 및 링크 플래그를 찾는다."""
    env_root = os.environ.get("OPENSSL_ROOT_DIR")
    prefixes = ([env_root] if env_root else []) + [
        "/opt/homebrew/opt/openssl@3",
        "/opt/homebrew/opt/openssl",
        "/usr/local/opt/openssl@3",
        "/usr/local/opt/openssl",
    ]
    for prefix in prefixes:
        if prefix and (Path(prefix) / "include" / "openssl" / "ssl.h").is_file():
            return [f"-I{prefix}/include"], [f"-L{prefix}/lib", "-lssl", "-lcrypto"]
    pkg = shutil.which("pkg-config")
    if pkg:
        cflags = subprocess.run([pkg, "--cflags", "openssl"], capture_output=True, text=True)
        libs = subprocess.run([pkg, "--libs", "openssl"], capture_output=True, text=True)
        if cflags.returncode == 0 and libs.returncode == 0:
            return cflags.stdout.split(), libs.stdout.split()
    if Path("/usr/include/openssl/ssl.h").is_file():
        return [], ["-lssl", "-lcrypto"]
    return None


# ---------------------------------------------------------------- 요약과 분류(가짜 입력으로 시험한다)

def makefile_lists(text):
    """Makefile의 SOURCES·RT_SOURCES 값(파일 이름 목록)이다."""
    values = {}
    for line in text.splitlines():
        found = re.match(r"^(SOURCES|RT_SOURCES)\s*:=\s*(.*)$", line)
        if found:
            values[found.group(1)] = found.group(2).split()
    return values.get("SOURCES", []), values.get("RT_SOURCES", [])


def counts(summary, key):
    item = summary.get(key) or {}
    return {"count": int(item.get("count", 0)), "covered": int(item.get("covered", 0))}


def _in_name_set(rel, names):
    return rel in names or Path(rel).name in names


def _lookup_not_measured(rel, not_measured):
    if rel in not_measured:
        return not_measured[rel]
    return not_measured.get(Path(rel).name)


def file_counts(export, proto):
    """llvm-cov export JSON에서 proto 아래(third_party 제외)의 파일별 줄·분기 수를 {상대 경로: {...}}로 돌려준다."""
    proto = str(Path(proto).resolve()) + os.sep
    found = {}
    for block in export.get("data", []):
        for item in block.get("files", []):
            name = str(Path(item["filename"]).resolve()) if os.path.isabs(item["filename"]) else item["filename"]
            if not name.startswith(proto):
                continue
            rel = Path(name[len(proto):]).as_posix()
            parts = rel.split("/")[:-1]
            if any(part == "third_party" or part.startswith("build") for part in parts):
                continue
            found[rel] = {"lines": counts(item["summary"], "lines"), "branches": counts(item["summary"], "branches")}
    return found


def shim_file_counts(export_data, root=ROOT):
    """llvm-cov export JSON에서 C99 stdlib 심 소스의 파일별 줄·분기 수를 {상대 경로: {...}}로 돌려준다.
    유니티 래퍼(*_shim.c)가 분할 C99 구현 파일(stdlib/salus/*.c)을 #include하므로 실행 영역이 있는
    stdlib/salus/*.c 전체를 집계한다."""
    root_res = Path(root).resolve()
    shim_set = set(C99_SHIMS)
    found = {}
    for block in export_data.get("data", []):
        for item in block.get("files", []):
            raw_name = item["filename"]
            if os.path.isabs(raw_name):
                try:
                    rel = Path(raw_name).resolve().relative_to(root_res).as_posix()
                except ValueError:
                    continue
            else:
                rel = Path(raw_name).as_posix()
            in_stdlib_c = rel.startswith("stdlib/salus/") and rel.endswith(".c")
            if not (rel in shim_set or in_stdlib_c):
                continue
            line_counts = counts(item["summary"], "lines")
            if rel not in shim_set and line_counts["count"] == 0:
                continue
            if rel in shim_set and line_counts["count"] == 0:
                continue
            found[rel] = {
                "lines": line_counts,
                "branches": counts(item["summary"], "branches"),
            }
    return found


def summarize_shims(found):
    """C99 stdlib 심 파일별 줄·분기 수치와 합계를 만든다."""
    files = []
    totals = {"lines": {"count": 0, "covered": 0}, "branches": {"count": 0, "covered": 0}}
    ordered = [rel for rel in C99_SHIMS if rel in found] + sorted(rel for rel in found if rel not in set(C99_SHIMS))
    for rel in ordered:
        part = found[rel]
        row = {"file": rel}
        for key in ("lines", "branches"):
            row[key] = dict(part[key], percent=percent(part[key]))
            add(totals[key], part[key])
        files.append(row)
    for key in totals:
        totals[key]["percent"] = percent(totals[key])
    return files, totals


def percent(part):
    """JSON의 percent다. 분수에서 한 번만 반올림한다(소수 둘째 자리)."""
    return suite_runner.percent_value(part["covered"], part["count"])


def add(total, part):
    total["count"] += part["count"]
    total["covered"] += part["covered"]


def summarize(merged, per_suite, all_files, sources, rt_sources, not_measured=NOT_MEASURED):
    """합산 수치(merged)와 묶음별 수치(per_suite: {묶음: file_counts})로 보고서의 files·totals·not_measured를 만든다.

    all_files는 처리계 디렉터리의 .cpp·.hpp(third_party 제외) 목록이다. 측정 대상이 아닌 파일은 0%로 합계에 섞지 않고
    사유와 함께 따로 둔다."""
    files, not_listed = [], []
    totals = {"lines": {"count": 0, "covered": 0}, "branches": {"count": 0, "covered": 0}}
    for rel in sorted(merged):
        row = {"file": rel, "lines": merged[rel]["lines"], "branches": merged[rel]["branches"],
               "by_suite": {name: {"lines_covered": data.get(rel, {}).get("lines", {}).get("covered", 0),
                                   "branches_covered": data.get(rel, {}).get("branches", {}).get("covered", 0)}
                            for name, data in per_suite.items()}}
        reason = _lookup_not_measured(rel, not_measured)
        if reason is not None:
            not_listed.append({"file": rel, "reason": reason,
                               "lines": row["lines"], "branches": row["branches"]})
            continue
        if _in_name_set(rel, sources) and _in_name_set(rel, rt_sources):
            row["note"] = SHARED_NOTE
        for key in ("lines", "branches"):
            row[key] = dict(row[key], percent=percent(row[key]))
            add(totals[key], row[key])
        files.append(row)
    for rel in sorted(set(all_files) - set(merged)):
        in_rt = _in_name_set(rel, rt_sources)
        in_src = _in_name_set(rel, sources)
        if rel.endswith(".cpp") and in_rt and not in_src:
            reason = RUNTIME_ONLY
        elif rel.endswith(".cpp") and not in_src:
            reason = UNLISTED
        else:
            reason = NO_REGIONS
        not_listed.append({"file": rel, "reason": reason})
    for key in totals:
        totals[key]["percent"] = percent(totals[key])
    return files, totals, not_listed


def suite_totals(data, excluded_files):
    total = {"lines": {"count": 0, "covered": 0}, "branches": {"count": 0, "covered": 0}}
    for rel, item in data.items():
        if _in_name_set(rel, excluded_files):
            continue
        for key in total:
            add(total[key], item[key])
    return {key: dict(value, percent=percent(value)) for key, value in total.items()}


def parse_exclusion(text):
    """`묶음:클래스.메서드=사유`를 (묶음, 시험, 사유)로 읽는다. 사유는 비울 수 없다."""
    head, sep, reason = text.partition("=")
    suite, colon, test = head.partition(":")
    if not (sep and colon and reason.strip() and suite.strip() and re.fullmatch(r"\w+\.\w+", test.strip())):
        raise ValueError(f"--exclude-test 형식은 묶음:클래스.메서드=사유 이다: {text!r}")
    return suite.strip(), test.strip(), reason.strip()


def compare(old, new):
    """두 보고서의 수치(합계, 파일별, 묶음별 합계)가 같은지 본다. 다른 항목의 설명 목록을 돌려준다."""
    problems = []
    if old.get("suites_run") != new.get("suites_run"):
        problems.append(f"묶음 집합이 다르다: {old.get('suites_run')} → {new.get('suites_run')}")
    if old.get("totals") != new.get("totals"):
        problems.append(f"합계가 다르다: {old.get('totals')} → {new.get('totals')}")
    before = {row["file"]: row for row in old.get("files") or []}
    after = {row["file"]: row for row in new.get("files") or []}
    for rel in sorted(set(before) | set(after)):
        a, b = before.get(rel), after.get(rel)
        if a is None or b is None:
            problems.append(f"{rel}: 한쪽 보고서에만 있다")
            continue
        for key in ("lines", "branches", "by_suite"):
            if a.get(key) != b.get(key):
                problems.append(f"{rel}: {key} {a.get(key)} → {b.get(key)}")
    old_suites = {s["suite"]: s.get("coverage") for s in old.get("suites") or []}
    for suite in new.get("suites") or []:
        if suite["suite"] in old_suites and old_suites[suite["suite"]] != suite.get("coverage"):
            problems.append(f"묶음 {suite['suite']}: {old_suites[suite['suite']]} → {suite.get('coverage')}")
    return problems


def fmt(part):
    """표의 칸이다. 백분율은 저장한 percent(소수 둘째 자리)를 다시 반올림하지 않고 분수에서 바로 구한다."""
    if not part["count"]:
        return "    -  " + " " * 14
    return f"{suite_runner.percent_text(part['covered'], part['count']):>6} {part['covered']:>6}/{part['count']:<6}"


def render(report):
    """사람이 읽는 표다."""
    if report.get("mode") == "shims-only":
        out = [f"Salus C99 stdlib 심 커버리지 · 커밋 {report['commit'] or '알 수 없음'} · {report['date']}"]
        if report["dirty"]:
            out.append("커밋 전 변경이 있는 경로: " + ", ".join(report["dirty"]))
        shim = report.get("shims") or {}
        if report["status"] != "passed":
            out.append("")
            out.append(f"C99 심 하니스 실행이 통과하지 않아 커버리지 수치를 내지 않는다: {shim.get('detail', '')}".rstrip())
            return "\n".join(out) + "\n"
        out.append("")
        out.append(f"{'심 파일':<36} {'줄':<22} {'분기':<22}")
        for row in shim.get("files", []):
            out.append(f"{row['file']:<36} {fmt(row['lines']):<22} {fmt(row['branches']):<22}")
        tot = shim.get("totals") or {"lines": {"count": 0, "covered": 0}, "branches": {"count": 0, "covered": 0}}
        out.append(f"{'합계(C99 심)':<36} {fmt(tot['lines']):<22} {fmt(tot['branches']):<22}")
        return "\n".join(out) + "\n"
    out = [f"Salus 처리계 층 1 커버리지 · 커밋 {report['commit'] or '알 수 없음'} · {report['date']}",
           f"묶음: {', '.join(report['suites_run'])}"]
    for item in report.get("excluded_tests", []):
        out.append(f"제외한 시험: {item['suite']}:{item['test']} ({item['reason']})")
    if report["dirty"]:
        out.append("커밋 전 변경이 있는 경로: " + ", ".join(report["dirty"]))
    out.append("")
    out.append(f"{'묶음':<14} {'상태':<8} {'시간':>7}  {'줄':<22} {'분기':<22}")
    for suite in report["suites"]:
        cov = suite.get("coverage")
        lines = fmt(cov["lines"]) if cov else ""
        branches = fmt(cov["branches"]) if cov else ""
        out.append(f"{suite['suite']:<14} {suite['status']:<8} {suite['seconds']:>6.0f}s  {lines:<22} {branches:<22}")
    for suite in report["suites"]:
        for name, reason in suite.get("skipped") or []:
            out.append(f"건너뛴 시험({suite['suite']}): {name} — {reason}")
    if report["status"] != "passed":
        out.append("")
        out.append("묶음이 통과하지 않아 커버리지 수치를 내지 않는다.")
        for suite in report["suites"]:
            if suite["status"] != "passed":
                out.append(f"- {suite['suite']}: {suite['status']} {suite.get('detail', '')}".rstrip())
                for key in ("failures", "errors"):
                    for name in suite.get(key, [])[:20]:
                        out.append(f"    {key[:-1]} {name}")
        return "\n".join(out) + "\n"
    out.append("")
    out.append(f"{'파일':<26} {'줄':<22} {'분기':<22}")
    for row in report["files"]:
        mark = " *" if "note" in row else ""
        out.append(f"{row['file']:<26} {fmt(row['lines']):<22} {fmt(row['branches']):<22}{mark}")
    out.append(f"{'합계(측정 대상)':<26} {fmt(report['totals']['lines']):<22} {fmt(report['totals']['branches']):<22}")
    if any("note" in row for row in report["files"]):
        out.append(f"* {SHARED_NOTE}")
    out.append("")
    out.append("측정 대상이 아닌 파일")
    for item in report["not_measured"]:
        extra = f" [처리계 실행 파일 안의 값: 줄 {fmt(item['lines']).strip()}]" if "lines" in item else ""
        out.append(f"- {item['file']}: {item['reason']}{extra}")
    outside = report.get("outside_repository") or []
    if outside:
        shown = ", ".join(outside[:10]) + (f" 외 {len(outside) - 10}개" if len(outside) > 10 else "")
        out.append(f"저장소 내용이 아닌 항목 {len(outside)}개가 작업 디렉터리에 있었다: {shown}")
    for item in report.get("stray_profiles", []):
        out.append(f"작업 디렉터리에 남은 프로파일을 옮겨 합산했다: {item['path']} ({item['suite']})")
    shim = report.get("shims")
    if shim and shim.get("status") == "passed":
        out.append("")
        out.append(f"{'심 파일':<36} {'줄':<22} {'분기':<22}")
        for row in shim.get("files", []):
            out.append(f"{row['file']:<36} {fmt(row['lines']):<22} {fmt(row['branches']):<22}")
        tot = shim.get("totals") or {"lines": {"count": 0, "covered": 0}, "branches": {"count": 0, "covered": 0}}
        out.append(f"{'합계(C99 심)':<36} {fmt(tot['lines']):<22} {fmt(tot['branches']):<22}")
    elif shim and shim.get("status") != "passed":
        out.append("")
        out.append(f"C99 심 하니스 실패: {shim.get('detail', '')}".rstrip())
    return "\n".join(out) + "\n"


# ---------------------------------------------------------------- 실행

def git(*argv):
    try:
        done = subprocess.run(["git", "-C", str(ROOT), *argv], capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.SubprocessError):
        return None
    return done.stdout if done.returncode == 0 else None


def outside_repository(root, build_dir):
    """작업 디렉터리에 있지만 저장소 내용(추적 파일과 .gitignore에 걸리지 않은 새 파일)이 아닌 항목이다. 디렉터리는
    맨 위 하나만 적는다(`examples/.claude/`). 시험이 디렉터리를 훑으면 이런 항목이 수치를 바꿀 수 있어(무시된
    `examples/.claude/`가 있으면 `cli_file.hpp`의 잡힌 분기가 2개 늘었다) 막지는 못하고 보고서에 남긴다. 빈 디렉터리는
    Git이 보여 주지 않으므로 파일 시스템을 직접 훑는다. 계측 빌드 디렉터리와 .git은 뺀다. Git이 없으면 None."""
    listed = git("ls-files", "-z", "-co", "--exclude-standard")
    if listed is None:
        return None
    files = {name for name in listed.split("\0") if name}
    folders = {str(Path(name).parent.as_posix()) for name in files}
    for name in list(folders):
        while name not in ("", "."):
            name = str(Path(name).parent.as_posix())
            folders.add(name)
    skip = {".git", f"{PROTO_REL}/{build_dir}"}
    for name in skip:   # 뺄 디렉터리의 상위는 저장소 내용이 없어도 들어가 본다
        parent = Path(name).parent.as_posix()
        while parent not in ("", "."):
            folders.add(parent)
            parent = Path(parent).parent.as_posix()
    found = []
    for folder, dirs, names in os.walk(root):
        rel = Path(folder).relative_to(root).as_posix()
        prefix = "" if rel == "." else rel + "/"
        for name in sorted(dirs):
            path = prefix + name
            if path not in skip and path not in folders:
                found.append(path + "/")
        dirs[:] = sorted(d for d in dirs if (prefix + d) in folders)
        found += [prefix + name for name in sorted(names)
                  if prefix + name not in files and prefix + name not in skip]
    return sorted(found)


def stray_profiles():
    """저장소 안의 .profraw(환경 변수를 물려받지 않은 자식이 작업 디렉터리에 쓴 것)를 찾는다."""
    found = set()
    for folder, dirs, names in os.walk(ROOT):
        dirs[:] = [d for d in dirs if d not in (".git", "node_modules")]
        found.update(os.path.join(folder, name) for name in names if name.endswith(".profraw"))
    return found


def build(build_dir, jobs, log):
    binary = PROTO / build_dir / "salus"
    cov_runtime = PROTO / build_dir / "libsalus_rt_cov.a"
    san_runtime = PROTO / build_dir / "libsalus_rt_sanitized.a"
    stamp = PROTO / build_dir / STAMP
    identity = f"CXX={os.environ.get('CXX', '')}\nCXXFLAGS={COVERAGE_FLAGS}\nRT_COV_FLAGS={RT_COVERAGE_FLAGS}\n"
    make = ["make", "-C", PROTO_REL, f"BUILD_DIR={build_dir}"]
    if (PROTO / build_dir).is_dir() and (not stamp.is_file() or stamp.read_text(encoding="utf-8") != identity):
        # 다른 플래그로 만든 목적 파일을 make는 낡았다고 보지 않는다. 지우고 다시 만든다.
        subprocess.run([*make, "clean"], cwd=ROOT, capture_output=True)
    argv = [*make, f"CXXFLAGS={COVERAGE_FLAGS}", f"RT_COV_FLAGS={RT_COVERAGE_FLAGS}", f"-j{jobs}",
            "all", "coverage-runtime", "sanitized-runtime"]
    started = time.monotonic()
    with open(log, "wb") as sink:
        done = subprocess.run(argv, cwd=ROOT, stdout=sink, stderr=subprocess.STDOUT)
    if done.returncode != 0 or not binary.is_file() or not cov_runtime.is_file() or not san_runtime.is_file():
        tail = Path(log).read_text(encoding="utf-8", errors="replace")[-3000:]
        raise Infra(f"계측 빌드 실패: {shlex.join(argv)}\n{tail}")
    stamp.write_text(identity, encoding="utf-8")
    return binary, round(time.monotonic() - started, 1), shlex.join(argv)


def cov_runtime_objects(build_dir, sources, rt_sources):
    """처리계 실행 파일에 없는 RT_SOURCES 전용 계측 목적 파일(cov-rt-*.o) 목록이다."""
    src_names = {Path(s).name for s in sources}
    bdir = PROTO / build_dir
    objs = []
    for name in rt_sources:
        if not name.endswith(".cpp") or Path(name).name in src_names:
            continue
        obj = bdir / f"cov-rt-{Path(name).stem}.o"
        if obj.is_file():
            objs.append(obj)
    return objs


def export(llvm_profdata, llvm_cov, raws, binary, work, name, extra_objects=()):
    profdata = work / f"{name}.profdata"
    raw_strs = [str(p) for p in raws]
    if len(raw_strs) > 64 and all("," not in s and "\n" not in s for s in raw_strs):
        list_file = work / f"{name}.proflist"
        list_file.write_text("\n".join(raw_strs) + "\n", encoding="utf-8")
        merge_cmd = [llvm_profdata, "merge", "-sparse", "-o", str(profdata), f"--input-files={list_file}"]
    else:
        merge_cmd = [llvm_profdata, "merge", "-sparse", "-o", str(profdata), *raw_strs]
    merged = subprocess.run(merge_cmd, capture_output=True, text=True)
    if merged.returncode != 0:
        raise Infra(f"llvm-profdata merge 실패({name}):\n{merged.stderr[-3000:]}")
    cov_argv = [llvm_cov, "export", "-summary-only", f"-instr-profile={profdata}", str(binary)]
    for obj in extra_objects:
        cov_argv.extend(["-object", str(obj)])
    done = subprocess.run(cov_argv, capture_output=True, text=True)
    if done.returncode != 0:
        raise Infra(f"llvm-cov export 실패({name}):\n{done.stderr[-3000:]}")
    warnings = [line for line in (merged.stderr + done.stderr).splitlines() if line.strip()]
    return json.loads(done.stdout), warnings


def source_files():
    files = []
    for p in PROTO.rglob("*"):
        if not p.is_file() or p.suffix not in (".cpp", ".hpp"):
            continue
        rel = p.relative_to(PROTO).as_posix()
        parts = rel.split("/")[:-1]
        if any(part == "third_party" or part.startswith("build") for part in parts):
            continue
        files.append(rel)
    return sorted(files)


def measure_shims(llvm_profdata, llvm_cov, cc=None, work=None, root=ROOT, extra_raws=()):
    """5개 C99 stdlib 심을 llvm 계측으로 컴파일하고 shim_sanitizer_harness.c를 실행해 커버리지를 잰다."""
    compiler = cc or find_tool("clang", "CC") or shutil.which("cc")
    if not compiler:
        raise Infra("C99 심 계측용 clang을 찾지 못했다 (CC 환경 변수 또는 PATH 확인)")
    openssl_flags = find_openssl_flags()
    if not openssl_flags:
        raise Infra("OpenSSL 헤더/라이브러리를 찾지 못했다 (OPENSSL_ROOT_DIR 또는 pkg-config openssl 확인)")
    ssl_cflags, ssl_libs = openssl_flags
    own_work = work is None
    work_dir = Path(work) if work is not None else Path(tempfile.mkdtemp(prefix="salus-shim-cov-"))
    try:
        harness_bin = work_dir / "shim_cov_harness"
        san_tmp = work_dir / "san_tmp"
        san_tmp.mkdir(parents=True, exist_ok=True)
        raw_path = work_dir / "shims.profraw"
        argv = [
            compiler,
            *SHIM_COV_FLAGS,
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{Path(root) / 'runtime/abi'}",
            *ssl_cflags,
            str(Path(root) / SHIM_HARNESS),
            *(str(Path(root) / s) for s in C99_SHIMS),
            *ssl_libs,
            "-lsqlite3",
            "-lpthread",
            "-o",
            str(harness_bin),
        ]
        started = time.monotonic()
        comp = subprocess.run(argv, cwd=root, capture_output=True, text=True)
        if comp.returncode != 0 or not harness_bin.is_file():
            detail = (comp.stderr + comp.stdout)[-3000:]
            raise Infra(f"C99 심 계측 빌드 실패: {shlex.join(argv)}\n{detail}")
        env = dict(os.environ, LLVM_PROFILE_FILE=str(raw_path))
        run = subprocess.run([str(harness_bin), str(san_tmp)], cwd=root, env=env, capture_output=True, text=True)
        if run.returncode != 0:
            detail = (run.stderr + run.stdout)[-2000:]
            return {
                "status": "failed",
                "harness": SHIM_HARNESS,
                "command": shlex.join(argv),
                "seconds": round(time.monotonic() - started, 1),
                "detail": detail or f"exit code {run.returncode}",
            }
        if not raw_path.is_file():
            raise Infra("C99 심 하니스 실행 후 .profraw 파일이 생성되지 않았다")
        all_raws = [raw_path, *extra_raws]
        data, warnings = export(llvm_profdata, llvm_cov, all_raws, harness_bin, work_dir, "shims")
        files, totals = summarize_shims(shim_file_counts(data, root))
        return {
            "status": "passed",
            "harness": SHIM_HARNESS,
            "command": shlex.join(argv),
            "seconds": round(time.monotonic() - started, 1),
            "files": files,
            "totals": totals,
            "warnings": warnings,
        }
    finally:
        if own_work:
            shutil.rmtree(work_dir, ignore_errors=True)


def measure(args):
    llvm_profdata = find_tool("llvm-profdata", "LLVM_PROFDATA")
    llvm_cov = find_tool("llvm-cov", "LLVM_COV")
    if not (llvm_profdata and llvm_cov):
        missing = [name for name, path in (("llvm-profdata", llvm_profdata), ("llvm-cov", llvm_cov)) if not path]
        raise Infra(f"{', '.join(missing)}을(를) 찾지 못했다. PATH, `xcrun -f`, {', '.join(KNOWN_TOOL_DIRS[:2])}를 "
                    "보았다. 처리계를 빌드하는 clang과 같은 LLVM 판의 도구를 PATH에 두거나 LLVM_PROFDATA·LLVM_COV로 "
                    "경로를 준다")
    head = (git("rev-parse", "HEAD") or "").strip() or None
    dirty_paths = [PROTO_REL, "tests", "tools"]
    if getattr(args, "with_shims", False) or getattr(args, "shims_only", False):
        dirty_paths.append("stdlib/salus")
    dirty = sorted({line[3:] for line in (git("status", "--porcelain", "--", *dirty_paths) or "").splitlines()
                    if line.strip()})
    if getattr(args, "shims_only", False):
        work = Path(tempfile.mkdtemp(prefix="salus-coverage-"))
        try:
            progress("C99 stdlib 심 계측 빌드·실행 중")
            shim_res = measure_shims(llvm_profdata, llvm_cov, work=work)
            report = {
                "schema": SCHEMA,
                "tool": "tools/coverage.py",
                "mode": "shims-only",
                "commit": head,
                "date": date.today().isoformat(),
                "dirty": dirty,
                "suites_run": [],
                "excluded_tests": [],
                "environment": {
                    "platform": f"{platform.system()} {platform.machine()}",
                    "python": platform.python_version(),
                    "cxx": first_line([os.environ.get("CXX") or "c++", "--version"]),
                    "llvm_cov": first_line([llvm_cov, "--version"]),
                    "llvm_profdata": first_line([llvm_profdata, "--version"]),
                },
                "status": shim_res["status"],
                "suites": [],
                "warnings": list(shim_res.get("warnings") or []),
                "shims": shim_res,
            }
            if args.keep_profiles:
                raw_out = Path(args.keep_profiles) / "shims"
                raw_out.mkdir(parents=True, exist_ok=True)
                prof = work / "shims.profraw"
                if prof.is_file():
                    shutil.copy2(prof, raw_out / "shims.profraw")
            return report
        finally:
            shutil.rmtree(work, ignore_errors=True)
    if not shutil.which("make"):
        raise Infra("make를 찾지 못했다")
    names = list(args.suites or DEFAULT_SUITES) + (list(SLOW_SUITES) if args.with_cli else [])
    unknown = [name for name in names if name not in suite_runner.SUITES]
    if unknown:
        raise Infra(f"알 수 없는 묶음: {', '.join(unknown)} (가능한 묶음: {', '.join(suite_runner.SUITES)})")
    fixed = [name for name in names if suite_runner.SUITES[name].arg == "none"]
    if fixed:
        raise Infra(f"{', '.join(fixed)}은(는) 실행 파일 경로를 받지 않아 계측 빌드를 가리킬 수 없다")
    exclusions = []
    for text in args.exclude_test:
        suite, test, reason = parse_exclusion(text)
        if suite not in names:
            raise Infra(f"--exclude-test의 묶음 {suite}을(를) 이번에 돌리지 않는다")
        exclusions.append({"suite": suite, "test": test, "reason": reason})
    report = {"schema": SCHEMA, "tool": "tools/coverage.py", "commit": head, "date": date.today().isoformat(),
              "dirty": dirty, "suites_run": names, "excluded_tests": exclusions,
              "environment": {"platform": f"{platform.system()} {platform.machine()}",
                              "python": platform.python_version(),
                              "cxx": first_line([os.environ.get("CXX") or "c++", "--version"]),
                              "llvm_cov": first_line([llvm_cov, "--version"]),
                              # 도구의 판만 남긴다. 설치 경로는 기계마다 달라 보고서에 적지 않는다.
                              "llvm_profdata": first_line([llvm_profdata, "--version"])},
              "status": "passed", "suites": [], "warnings": [], "stray_profiles": [],
              "outside_repository": outside_repository(ROOT, args.build_dir)}
    work = Path(tempfile.mkdtemp(prefix="salus-coverage-"))
    try:
        progress(f"계측 빌드: {PROTO_REL}/{args.build_dir}")
        binary, seconds, command = build(args.build_dir, args.jobs, work / "build.log")
        report["build"] = {"dir": f"{PROTO_REL}/{args.build_dir}", "command": command, "seconds": seconds}
        sources, rt_sources = makefile_lists((PROTO / "Makefile").read_text(encoding="utf-8"))
        rt_objects = cov_runtime_objects(args.build_dir, sources, rt_sources)
        before = stray_profiles()
        if before:
            report["warnings"].append("측정 전부터 저장소에 .profraw가 있었다(합산하지 않음): " + ", ".join(sorted(before)))
        per_suite = {}
        suite_profdatas = []
        for name in names:
            suite = suite_runner.SUITES[name]
            raw_dir = work / "raw" / name
            raw_dir.mkdir(parents=True)
            # Use per-process %p profiles instead of %4m online merging: compiled native
            # binaries link different subsets of libsalus_rt_cov.a and collide on %m
            # module signatures under LLVM 18, emitting profile-merge errors to stderr.
            env = dict(os.environ, LLVM_PROFILE_FILE=str(raw_dir / "p-%p.profraw"), SALUS_RT_COVERAGE="1")
            if suite.build_env:
                env["CXXFLAGS"] = COVERAGE_FLAGS
            progress(f"{name} 실행 중")
            result = suite_runner.run_suite(
                suite, binary, exclude=[e["test"] for e in exclusions if e["suite"] == name], env=env,
                timeout=args.timeout or SUITE_TIMEOUT.get(name, DEFAULT_TIMEOUT), log=str(work / f"{name}.log"))
            for path in sorted(stray_profiles() - before):
                target = raw_dir / f"stray-{len(report['stray_profiles'])}.profraw"
                shutil.move(path, target)
                report["stray_profiles"].append({"suite": name, "path": os.path.relpath(path, ROOT)})
            missing = sorted({e["test"] for e in exclusions if e["suite"] == name} - set(result.get("excluded", [])))
            if result["status"] == "passed" and missing:
                result["status"], result["detail"] = "error", f"제외로 지정한 시험이 묶음에 없다: {', '.join(missing)}"
            report["suites"].append(result)
            progress(f"{name}: {result['status']} ({result['seconds']}s)")
            if result["status"] != "passed":
                report["status"] = "error" if result["status"] == "error" else "failed"
                break
            raws = sorted(raw_dir.glob("*.profraw"))
            if not raws:
                raise Infra(f"{name}: 프로파일이 하나도 생기지 않았다(계측 실행 파일을 쓰지 않았을 수 있다)")
            data, warnings = export(llvm_profdata, llvm_cov, raws, binary, work, name, extra_objects=rt_objects)
            per_suite[name] = file_counts(data, PROTO)
            report["warnings"] += [f"{name}: {w}" for w in warnings]
            suite_profdatas.append(work / f"{name}.profdata")
            if not args.keep_profiles:
                shutil.rmtree(raw_dir, ignore_errors=True)
        if report["status"] == "passed":
            data, warnings = export(llvm_profdata, llvm_cov, suite_profdatas, binary, work, "merged",
                                    extra_objects=rt_objects)
            report["warnings"] += [f"merged: {w}" for w in warnings]
            files, totals, not_measured = summarize(file_counts(data, PROTO), per_suite, source_files(),
                                                    sources, rt_sources)
            report.update(files=files, totals=totals, not_measured=not_measured)
            for suite in report["suites"]:
                suite["coverage"] = suite_totals(per_suite[suite["suite"]], set(NOT_MEASURED))
            if getattr(args, "with_shims", False):
                progress("C99 stdlib 심 계측 빌드·실행 중")
                shim_res = measure_shims(llvm_profdata, llvm_cov, work=work, extra_raws=suite_profdatas)
                report["shims"] = shim_res
                report["warnings"] += [f"shims: {w}" for w in shim_res.get("warnings") or []]
                if shim_res["status"] != "passed":
                    report["status"] = "failed"
                elif shim_res.get("files"):
                    for row in shim_res["files"]:
                        files.append({
                            "file": row["file"],
                            "lines": dict(row["lines"]),
                            "branches": dict(row["branches"]),
                        })
                    files.sort(key=lambda r: r["file"])
                    for key in ("lines", "branches"):
                        add(totals[key], shim_res["totals"][key])
                        totals[key]["percent"] = percent(totals[key])
        if args.keep_profiles:
            shutil.copytree(work / "raw", Path(args.keep_profiles) / "raw", dirs_exist_ok=True)
            shim_prof = work / "shims.profraw"
            if shim_prof.is_file():
                shutil.copy2(shim_prof, Path(args.keep_profiles) / "shims.profraw")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    return report


def progress(message):
    print(message, file=sys.stderr, flush=True)


def main(argv=None):
    ap = argparse.ArgumentParser(description="처리계 C++ 소스의 줄·분기 커버리지(층 1)를 잰다. "
                                 "종료 코드: 0 측정 완료, 1 묶음 실패·--compare 불일치, 2 도구·환경 문제.")
    ap.add_argument("--suites", type=lambda text: [s for s in text.split(",") if s],
                    help=f"돌릴 묶음(쉼표로 구분). 기본: {','.join(DEFAULT_SUITES)}")
    ap.add_argument("--with-cli", action="store_true", help="tests/prototype/test_cli.py(cli 묶음)까지 돌린다")
    ap.add_argument("--with-shims", action="store_true",
                    help="C99 stdlib 심 커버리지(tests/prototype/shim_sanitizer_harness.c)도 함께 잰다")
    ap.add_argument("--shims-only", action="store_true",
                    help="처리계 빌드 없이 C99 stdlib 심 커버리지만 잰다")
    ap.add_argument("--exclude-test", action="append", default=[], metavar="묶음:클래스.메서드=사유",
                    help="알려진 환경 제한으로 돌리지 않을 시험. 보고서에 사유와 함께 남는다")
    ap.add_argument("--build-dir", default=DEFAULT_BUILD, help=f"{PROTO_REL} 아래의 계측 빌드 디렉터리")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4, help="make -j 값")
    ap.add_argument("--timeout", type=int, help="묶음 하나의 시간 상한(초)")
    ap.add_argument("--json", metavar="PATH", help="기계 판독 보고서를 이 파일에 쓴다")
    ap.add_argument("--compare", metavar="PATH", help="이전 보고서와 수치가 같은지 본다")
    ap.add_argument("--keep-profiles", metavar="DIR", help="profraw를 이 디렉터리에 남긴다")
    ap.add_argument("--list-suites", action="store_true", help="묶음 이름과 파일을 보여 주고 끝낸다")
    args = ap.parse_args(argv)
    if args.list_suites:
        for name, suite in suite_runner.SUITES.items():
            tag = ("기본" if name in DEFAULT_SUITES else "--with-cli" if name in SLOW_SUITES
                   else "쓸 수 없음" if suite.arg == "none" else "선택")
            print(f"{name:<14} {tag:<10} {suite.path}")
        return 0
    if args.build_dir in ("build", "") or "/" in args.build_dir or re.search(r'[$\s"\\`]', args.build_dir):
        print(f"--build-dir는 {PROTO_REL} 바로 아래의 전용 디렉터리 이름이다(일반 빌드 build는 쓰지 않는다)",
              file=sys.stderr)
        return 2
    try:
        report = measure(args)
    except (Infra, ValueError, OSError) as exc:
        print(f"오류: {exc}", file=sys.stderr)
        return 2
    sys.stdout.write(render(report))
    if args.json:
        Path(args.json).parent.mkdir(parents=True, exist_ok=True)
        Path(args.json).write_text(json.dumps(report, ensure_ascii=False, indent=1) + "\n", encoding="utf-8")
    code = {"passed": 0, "failed": 1, "error": 2}[report["status"]]
    if args.compare and code == 0:
        problems = compare(json.loads(Path(args.compare).read_text(encoding="utf-8")), report)
        print("이전 보고서와 수치 일치" if not problems else "이전 보고서와 다르다:\n" + "\n".join(problems))
        code = 1 if problems else 0
    return code


if __name__ == "__main__":
    sys.exit(main())
