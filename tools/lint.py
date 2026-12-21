#!/usr/bin/env python3
"""처리계 C++ 소스(compiler/prototype/*.cpp)를 clang++의 경고로 정적 검사한다. tools/verify.py의 lint 단계가 부른다.

    python3 -B tools/lint.py              # 켠 경고를 오류로 올려 검사한다(-fsyntax-only, 목적 파일을 만들지 않는다)
    python3 -B tools/lint.py --withheld   # 보류한 경고마다 지금 소스가 내는 건수(위치 기준)를 센다. 판정하지 않는다

컴파일러는 SALUS_CLANGXX가 있으면 그 값, 없으면 PATH의 clang++다. 종료 코드는 경고 없음 0, 켠 경고가 하나라도 나오면 1,
컴파일러 없음·컴파일 실패 같은 환경 문제 2다. 컴파일 오류가 있는 파일은 켠 경고가 함께 나와도 2로 센다. 기본 경고
(-Wall -Wextra -Wpedantic)가 빠지거나 켠 경고 가운데 컴파일러가 아는 것이 하나도 없어도 검사하지 않은 통과 대신 2다.

켠 경고(ENABLED)는 Makefile의 -Wall -Wextra -Wpedantic에 더해 지금 소스에서 한 건도 나오지 않는 것만 골랐다. 경고가 나오는
것은 소스를 고치지 않고 보류(WITHHELD)에 두었다. 보류한 경고를 켜려면 그 경고의 위치를 먼저 고친 뒤 ENABLED로 옮긴다.
목록은 Apple clang 21에서 정했다. 검사 전에 컴파일러가 각 이름을 아는지 빈 입력으로 확인하고, 모르는 이름은 빼고 나머지로
검사한다. 뺀 이름은 출력에 "이 컴파일러가 지원하지 않는 경고"로 적는다(조용히 빼지 않는다).
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE_DIR = ROOT / "compiler/prototype"
LAYER_DIRS = ("frontend", "typeck", "mir", "codegen", "runtime", "cli")
STD_FLAGS = ("-std=c++20", "-pthread")
BASE_WARNINGS = ("-Wall", "-Wextra", "-Wpedantic")  # Makefile의 WARN_FLAGS와 같다
ENABLED = (
    "-Wold-style-cast", "-Wnon-virtual-dtor", "-Woverloaded-virtual", "-Wnull-dereference", "-Wformat=2",
    "-Wimplicit-fallthrough", "-Wcast-align", "-Wcast-qual", "-Wunreachable-code-aggressive", "-Wextra-semi",
    "-Wextra-semi-stmt", "-Wcomma", "-Wrange-loop-analysis", "-Wrange-loop-construct", "-Wloop-analysis",
    "-Wfor-loop-analysis", "-Wthread-safety", "-Wdeprecated", "-Wundef", "-Wunused-member-function",
    "-Wunused-template", "-Wunused-macros", "-Wunused-exception-parameter", "-Wunused-lambda-capture",
    "-Wheader-hygiene", "-Wmissing-variable-declarations", "-Wzero-as-null-pointer-constant", "-Wsuggest-override",
    "-Wsuggest-destructor-override", "-Winconsistent-missing-destructor-override", "-Wnewline-eof",
    "-Wredundant-parens", "-Wself-assign", "-Wstring-conversion", "-Wtautological-compare", "-Wmove",
    "-Wpessimizing-move", "-Wredundant-move", "-Wreturn-std-move", "-Wduplicate-enum", "-Wassign-enum",
    "-Wconditional-uninitialized", "-Wsometimes-uninitialized", "-Wuninitialized",
    "-Wimplicit-int-float-conversion", "-Wfloat-conversion", "-Wbad-function-cast", "-Wcast-function-type",
    "-Wdeprecated-copy-with-user-provided-dtor", "-Wglobal-constructors", "-Wmissing-braces",
    "-Wmissing-field-initializers", "-Wreserved-identifier", "-Wdocumentation", "-Wvla",
    "-Warray-bounds-pointer-arithmetic",
)
# 지금 소스가 경고를 내서 켜지 않은 것이다. 건수는 --withheld로 다시 센다(같은 헤더의 같은 위치는 한 번만 센다).
WITHHELD = (
    "-Wsign-conversion", "-Wshorten-64-to-32", "-Wshadow-all", "-Wunsafe-buffer-usage", "-Wmissing-prototypes",
    "-Wswitch-enum", "-Wexit-time-destructors", "-Wfloat-equal", "-Wweak-vtables", "-Wdouble-promotion",
    "-Wmissing-noreturn", "-Wctad-maybe-unsupported", "-Wcovered-switch-default",
)
TIMEOUT = 300
# `파일:줄:열: warning: 설명 [-W이름]`. -Werror에서는 `error: 설명 [-Werror,-W이름]`이므로 괄호 안의 마지막 이름을 쓴다.
WARNING = re.compile(r"^(?P<loc>[^\s:][^:]*:\d+:\d+): (?:warning|error): .*\[(?P<flags>-W[^\]]*)\]$", re.MULTILINE)
UNKNOWN = re.compile(r"unknown warning option '([^']+)'")


class LintError(Exception):
    """환경 문제(종료 코드 2)."""


def compiler():
    name = os.environ.get("SALUS_CLANGXX") or "clang++"
    path = shutil.which(name)
    if not path:
        raise LintError(f"컴파일러를 찾을 수 없다: {name} (SALUS_CLANGXX로 경로를 줄 수 있다)")
    return path


def sources(directory):
    files = []
    for path in directory.rglob("*.cpp"):
        if not path.is_file():
            continue
        parts = path.relative_to(directory).parts[:-1]
        if any(part == "third_party" or part.startswith("build") for part in parts):
            continue
        files.append(path)
    files.sort()
    if not files:
        raise LintError(f"검사할 소스가 없다: {directory}")
    return files


def include_flags(source_dir):
    flags = ["-I."]
    for layer in LAYER_DIRS:
        if (source_dir / layer).is_dir():
            flags.append(f"-I{layer}")
    return flags


def supported(cxx, flags):
    """(쓸 수 있는 이름, 이 컴파일러가 모르는 이름). 빈 입력을 한 번 컴파일해 모르는 경고 이름을 모은다."""
    argv = [cxx, "-fsyntax-only", "-x", "c++", *STD_FLAGS, *flags, "-Werror=unknown-warning-option", "-"]
    try:
        run = subprocess.run(argv, input=b"", capture_output=True, timeout=TIMEOUT)
    except (subprocess.TimeoutExpired, OSError) as exc:
        raise LintError(f"경고 이름 확인 실패: {cxx}: {exc}")
    text = (run.stdout + run.stderr).decode("utf-8", "replace")
    unknown = set(UNKNOWN.findall(text))
    if run.returncode != 0 and not unknown:
        raise LintError(f"빈 입력도 컴파일하지 못했다: {cxx}\n{text.strip()[-1000:]}")
    return [flag for flag in flags if flag not in unknown], sorted(unknown)


def check_one(cxx, source, flags, source_dir):
    """(종료 코드, 출력). 출력은 표준 오류다(-fsyntax-only는 표준 출력에 쓰지 않는다)."""
    rel = source.relative_to(source_dir).as_posix()
    argv = [cxx, "-fsyntax-only", *STD_FLAGS, *include_flags(source_dir), *flags, "-Werror=unknown-warning-option", rel]
    try:
        run = subprocess.run(argv, cwd=source_dir, stdin=subprocess.DEVNULL, capture_output=True, timeout=TIMEOUT)
    except subprocess.TimeoutExpired:
        raise LintError(f"{TIMEOUT}초 시간 초과: {rel}")
    except OSError as exc:
        raise LintError(f"실행 실패: {cxx}: {exc}")
    return run.returncode, (run.stdout + run.stderr).decode("utf-8", "replace")


def check_all(cxx, files, flags, workers, source_dir):
    """파일마다 컴파일러를 한 번 부른다. 파일 순서대로 (파일, 종료 코드, 출력)을 돌려준다."""
    with ThreadPoolExecutor(max_workers=workers) as pool:
        results = list(pool.map(lambda path: check_one(cxx, path, flags, source_dir), files))
    return [(path, rc, text) for path, (rc, text) in zip(files, results)]


# 경고가 아닌 컴파일 오류 줄(`파일:줄:열: error: …`에 [-W…]가 없다)이다.
COMPILE_ERROR = re.compile(r"^[^\s:][^:]*:\d+:\d+: (?:fatal )?error: (?!.*\[-W[^\]]*\]$).*$", re.MULTILINE)


def unsupported_line(unknown):
    return [f"이 컴파일러가 지원하지 않는 경고 {len(unknown)}개(검사하지 않음): " + ", ".join(unknown)] if unknown else []


def findings(text):
    """출력에서 (위치, 경고 이름)을 모은다."""
    return [(m["loc"], m["flags"].split(",")[-1]) for m in WARNING.finditer(text)]


def lint(directory, workers):
    """켠 경고를 오류로 올려 검사한다. (종료 코드, 보고 줄 목록)."""
    cxx = compiler()
    files = sources(directory)
    flags, unknown = supported(cxx, [*BASE_WARNINGS, *ENABLED])
    # 기본 경고 셋이 빠지거나 켠 경고가 하나도 남지 않으면 아무것도 검사하지 않은 통과가 된다. 환경 문제로 멈춘다.
    lacking = [flag for flag in ("-Wall", "-Wextra", "-Wpedantic") if flag not in flags]
    if lacking or not [flag for flag in flags if flag not in BASE_WARNINGS]:
        raise LintError("검사할 경고가 모자라다: " + (f"기본 경고 {', '.join(lacking)} 없음" if lacking
                                                     else "켠 경고(ENABLED) 가운데 이 컴파일러가 아는 것이 없다")
                        + ("" if not unknown else " · 지원하지 않음: " + ", ".join(unknown)))
    lines, failed, broken = [], 0, []
    for path, rc, text in check_all(cxx, files, [*flags, "-Werror"], workers, directory):
        if rc == 0:
            continue
        if COMPILE_ERROR.search(text) or not findings(text):  # 헤더 없음 같은 컴파일 오류다
            broken.append(f"{path.name}: 컴파일 실패\n{text.strip()[-2000:]}")
            continue
        failed += 1
        lines.append(text.rstrip())
    if broken:
        raise LintError("\n".join(broken))
    seen = {item for line in lines for item in findings(line)}
    summary = [f"처리계 C++ 정적 검사 · 파일 {len(files)}개 · 켠 경고 {len(flags)}개(-Werror) · "
               f"보류 {len(WITHHELD)}개(--withheld로 건수 확인)", *unsupported_line(unknown)]
    if failed:
        return 1, [*lines, *summary, f"경고 {len(seen)}건(위치 기준) · 파일 {failed}개"]
    return 0, [*summary, "경고 0건"]


def withheld(directory, workers):
    """보류한 경고를 경고로만 켜서 경고 이름별 위치 수를 센다. 판정하지 않으므로 종료 코드는 늘 0(환경 문제면 2)."""
    cxx = compiler()
    files = sources(directory)
    counts = {}
    flags, unknown = supported(cxx, [*BASE_WARNINGS, *WITHHELD])
    for _, _, text in check_all(cxx, files, flags, workers, directory):
        for loc, flag in set(findings(text)):
            counts.setdefault(flag, set()).add(loc)
    ranked = sorted(counts.items(), key=lambda item: (-len(item[1]), item[0]))
    lines = [f"{len(locs):5d}  {flag}" for flag, locs in ranked]
    total = len({(loc, flag) for flag, locs in counts.items() for loc in locs})
    return 0, [f"보류한 경고 {len(WITHHELD)}개 · 파일 {len(files)}개 · 경고 이름별 위치 수", *lines, f"합계 {total}건",
               *unsupported_line(unknown)]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--withheld", action="store_true", help="보류한 경고의 건수만 센다(판정하지 않는다)")
    ap.add_argument("--source-dir", type=Path, default=SOURCE_DIR, help=argparse.SUPPRESS)  # 시험용
    ap.add_argument("--workers", type=int, default=os.cpu_count() or 1, help="동시에 검사할 파일 수")
    args = ap.parse_args(argv)
    try:
        code, lines = (withheld if args.withheld else lint)(args.source_dir, max(1, args.workers))
    except LintError as exc:
        print(f"오류: {exc}", file=sys.stderr)
        return 2
    print("\n".join(lines))
    return code


if __name__ == "__main__":
    sys.exit(main())
