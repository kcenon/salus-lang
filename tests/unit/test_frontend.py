"""프런트엔드 C++ 단위 시험(tests/unit/frontend.cpp)을 빌드해 실행한다.

compiler/prototype/Makefile을 make로 그대로 읽어 들이고 단위 시험 목표 하나(UNIT_MAKEFILE)만 더해 빌드한다. 그래서
목적 파일을 만든 것과 같은 도구 체인을 쓴다. frontend.cpp는 `$(CXX) $(STD_FLAGS) $(WARN_FLAGS) $(CXXFLAGS)`로 컴파일하고
(Makefile:47), 빌드 디렉터리의 컴파일러 목적 파일(OBJECTS에서 main.o를 뺀 것, monocypher.o 포함)과 컴파일러 실행 파일과
같은 `$(CXX) -pthread $(CXXFLAGS) $(LDFLAGS)`로 링크한다(Makefile:41). CXX·CXXFLAGS·LDFLAGS는 make와 같이 환경 변수가
Makefile의 기본값을 대신한다. 이 목표에는 전제 조건이 없어 make가 목적 파일을 다시 만들지 않는다.
실행 결과는 종료 코드, 표준 출력 전체(표마다 통과 건수 요약 줄), 빈 표준 오류로 정확히 대조한다.
표에서 사례가 빠지거나 하나라도 틀리면 요약 줄이 달라져 실패한다.

실행:
    python3 -IB tests/unit/test_frontend.py [salus 실행 파일 또는 빌드 디렉터리]
다른 CXXFLAGS·CXX·LDFLAGS로 만든 빌드는 그 빌드에 준 값을 make와 같이 환경 변수로 준다(make의 명령줄 변수는 make가
환경 변수로 넘기므로 `make test`에서는 따로 줄 필요가 없다).
    CXXFLAGS='-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined' \\
        python3 -IB tests/unit/test_frontend.py compiler/prototype/build-sanitize
빌드 디렉터리·목적 파일·make가 없거나 목적 파일이 소스보다 오래되었으면 건너뛰지 않고 실패한다. 오래되었는지는
make -q에 목적 파일마다 묻는다(.d 의존성과 monocypher.o처럼 .d 없이 Makefile에 적힌 전제 조건을 make가 그대로 본다.
빌드 디렉터리는 .d의 목표에 적힌, 빌드할 때 쓴 상대·절대 표기 그대로 준다).
frontend.cpp 경로와 출력 경로는 make 변수 확장과 셸 해석을 거치지 않게 환경 변수로 넘긴다($·공백이 든 경로도 그대로다).
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PROTOTYPE = ROOT / "compiler/prototype"
SOURCE = Path(__file__).resolve().with_name("frontend.cpp")
BUILD_DIR = PROTOTYPE / "build"

# frontend.cpp 표마다의 통과 건수다. 사례를 더하거나 빼면 여기도 손으로 고친다.
EXPECTED_STDOUT = (
    "format_number: 24 passed\n"
    "float_bounds: 12 passed\n"
    "i32: 38 passed\n"
    "scalar_text: 24 passed\n"
    "text_functions: 20 passed\n"
    "units: 110 passed\n"
    "schedule_path: 27 passed\n"
    "fingerprint: 13 passed\n"
    "project_manifest: 16 passed\n"
    "project_manifest_report: 9 passed\n"
    "parse_for_check: 11 passed\n"
    "parse_expression: 14 passed\n"
    "format_pieces: 4 passed\n"
    "reload_interface: 12 passed\n"
    "concrete_syntax: 5 passed\n"
    "generated_programs: 73 passed\n"
    "editor_and_hits: 15 passed\n"
    "syntax_helpers: 9 passed\n"
    "ownership: 97 passed\n"
    "owned_cell: 10 passed\n"
    "shared_cell: 12 passed\n"
    "move_closure: 12 passed\n"
    "unsigned_scalars: 10 passed\n"
    "block_constants: 7 passed\n"
    "i64_widening: 8 passed\n"
    "checked_results: 10 passed\n"
    "mir_guards: 7 passed\n"
    "mir_input: 5 passed\n"
    "mir_projections: 10 passed\n"
    "array_write: 5 passed\n"
    "decimal_f32: 4 passed\n"
    "derive_clone: 3 passed\n"
    "intrusive_arc_and_array_release: 4 passed\n"
    "test_only_and_type_aliases: 8 passed\n"
    "stage4_ucum_and_release_hardening: 6 passed\n"
    "type_expr_ast: 10 passed\n"
    "type_id_core: 11 passed\n"
    "struct_meta_and_spec_cache: 10 passed\n"
    "local_int_float_inference: 12 passed\n"
    "mir_verify: 18 passed\n"
    "mir_breakpoints: 7 passed\n"
    "cpu_job_pool: 9 passed\n"
    "OK\n"
)


# make -f Makefile -f 이 파일 로 읽는다. Makefile의 변수·quote 함수를 그대로 쓴다.
# frontend.cpp 경로와 출력 경로는 환경 변수 SALUS_UNIT_SOURCE·SALUS_UNIT_OUT으로 넘기고 레시피에서 셸 변수 "$$…"로 읽는다.
# make는 $$를 $로 바꿀 뿐 값을 확장하지 않고(환경에서 온 변수는 레시피 환경에 바뀌지 않고 넘어간다), 셸은 큰따옴표 안의
# 변수 확장 결과를 다시 해석하지 않는다. 그래서 경로의 $·공백·따옴표가 그대로 남는다. -I.는 레시피의 작업 디렉터리
# (make -C compiler/prototype)이고 저장소 경로를 셸 문자열에 넣지 않는다.
UNIT_MAKEFILE = """\
UNIT_OBJECTS := $(filter-out $(BUILD_DIR)/main.o,$(OBJECTS))
.PHONY: salus-frontend-unit
salus-frontend-unit:
\t$(CXX) $(STD_FLAGS) $(WARN_FLAGS) $(CXXFLAGS) $(INC_FLAGS) -c -o "$$SALUS_UNIT_OUT.o" "$$SALUS_UNIT_SOURCE"
\t$(CXX) -pthread $(CXXFLAGS) $(LDFLAGS) -o "$$SALUS_UNIT_OUT" "$$SALUS_UNIT_OUT.o" $(call quote,$(UNIT_OBJECTS)) $(NATIVE_LOADER_LIBS)
"""
# Makefile의 OBJECTS(addprefix)와 quote(큰따옴표)가 그대로 다루지 못하는 빌드 디렉터리 경로 글자다.
UNSAFE_BUILD_PATH = re.compile(r'[$\s"\\`]')
# 바깥 make(make test)의 명령줄 변수와 작업 서버 설정이 안쪽 make에 섞이지 않게 지운다. CXX·CXXFLAGS·LDFLAGS는 남긴다.
MAKE_CONTROL = ("MAKEFLAGS", "MFLAGS", "MAKELEVEL", "MAKEOVERRIDES", "GNUMAKEFLAGS")


def makefile_variables():
    """Makefile의 단순 대입(:=)과 조건 대입(?=) 값을 읽는다. 줄 잇기는 쓰지 않는 형식이다."""
    values = {}
    for line in (PROTOTYPE / "Makefile").read_text(encoding="utf-8").splitlines():
        match = re.match(r"^([A-Z_]+)\s*(:=|\?=)\s*(.*)$", line)
        if match:
            values.setdefault(match.group(1), match.group(3).strip())
    return values


def make_environ():
    """바깥 make(make test)의 명령줄 변수와 작업 서버 설정을 지운 환경이다. CXX·CXXFLAGS·LDFLAGS는 남긴다."""
    return {key: value for key, value in os.environ.items() if key not in MAKE_CONTROL}


def build_argument():
    """make에 줄 BUILD_DIR 값이다. compiler/prototype 아래면 make로 만들 때와 같은 상대 표기다. 그래야 .d 의존성 파일의
    목표 이름과 OBJECTS가 같은 경로를 가리킨다."""
    return str(Path(os.path.relpath(BUILD_DIR, PROTOTYPE)) if BUILD_DIR.is_relative_to(PROTOTYPE) else BUILD_DIR)


def build_notations(objects):
    """make -q에 줄 BUILD_DIR 표기들이다. .d 의존성 파일의 목표 이름은 빌드할 때 make에 준 BUILD_DIR 표기(상대·절대)를
    그대로 쓰고, make는 같은 글자의 목표에만 그 헤더 의존성을 적용한다. 다른 표기로 물으면 패턴 규칙(.cpp)만 보여 헤더
    변경을 놓친다. 그래서 .d 파일의 목표에서 빌드가 쓴 표기를 읽어 그 표기들로 묻는다. .d가 하나도 없으면 make로 만들 때와
    같은 기본 표기(build_argument)다. .d가 없는 monocypher.o는 Makefile의 규칙이 어느 표기에서나 같다."""
    found = set()
    for obj in objects:
        dependency = obj.with_suffix(".d")
        if dependency.is_file():
            target = dependency.read_text(encoding="utf-8").split(":", 1)[0].strip()
            if target.endswith("/" + obj.name):
                found.add(target[:-len(obj.name) - 1])
    return sorted(found) or [build_argument()]


def stale_objects(objects):
    """make -q로 목적 파일이 최신인지 묻는다. make는 목적 파일을 만든 규칙 그대로(.d 의존성, .d가 없는 monocypher.o는
    Makefile에 적은 monocypher.c·monocypher.h) 판단한다. 빌드가 쓴 표기마다 묻고(build_notations) 어느 표기에서든 다시
    만들어야 하는 목적 파일 이름과, make가 판단하지 못한 경우(종료 코드 2)의 오류 출력을 돌려준다."""
    def ask(build, targets):
        return subprocess.run(["make", "-q", "-C", str(PROTOTYPE), "-f", "Makefile", f"BUILD_DIR={build}", *targets],
                              env=make_environ(), capture_output=True, text=True, timeout=120)
    stale = []
    for build in build_notations(objects):
        targets = [f"{build}/{obj.name}" for obj in objects]
        whole = ask(build, targets)
        if whole.returncode not in (0, 1):
            return [], whole.stdout + whole.stderr
        if whole.returncode == 1:
            stale += [obj.name for obj, target in zip(objects, targets)
                      if obj.name not in stale and ask(build, [target]).returncode != 0]
    return stale, ""


class FrontendUnit(unittest.TestCase):
    maxDiff = None

    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix="salus unit ")
        self.addCleanup(scratch.cleanup)
        self.dir = Path(scratch.name)

    def check_build_directory(self):
        """목적 파일이 모두 있고 소스보다 새로운지 본다. 링크에 쓰는 목록은 make가 OBJECTS에서 다시 계산한다."""
        variables = makefile_variables()
        if "SOURCES" not in variables:
            self.fail("compiler/prototype/Makefile에서 SOURCES를 찾지 못했다(하네스의 Makefile 해석을 고쳐야 한다)")
        if not shutil.which("make"):
            self.fail("make를 찾을 수 없다. 목적 파일을 만든 Makefile로 단위 시험을 빌드한다")
        if not BUILD_DIR.is_dir():
            self.fail(f"빌드 디렉터리 {BUILD_DIR}가 없다. 먼저 make -C compiler/prototype을 실행한다")
        sources = [s for s in variables["SOURCES"].split() if s != "main.cpp"]
        objects = [BUILD_DIR / (Path(s).stem + ".o") for s in sources] + [BUILD_DIR / "monocypher.o"]
        missing = [o.name for o in objects if not o.is_file()]
        if missing:
            self.fail(f"{BUILD_DIR}에 목적 파일이 없다: {' '.join(missing)}. 먼저 make를 실행한다")
        if UNSAFE_BUILD_PATH.search(build_argument()):
            self.fail(f"빌드 디렉터리 경로 {build_argument()!r}에 $·공백·따옴표가 있다. Makefile의 OBJECTS·quote가 이 경로를 "
                      "그대로 다루지 못하므로 다른 빌드 디렉터리를 쓴다")
        stale, error = stale_objects(objects)
        if error:
            self.fail(f"make -q가 목적 파일의 최신 여부를 판단하지 못했다:\n{error}")
        if stale:
            self.fail(f"{BUILD_DIR}의 목적 파일이 소스보다 오래되었다(make -q): {', '.join(stale)}. 먼저 make를 실행한다")

    def make_unit(self, exe):
        """Makefile의 도구 체인으로 단위 시험 실행 파일을 만든다. 빌드 디렉터리는 make로 만들 때와 같은 표기로 준다
        (compiler/prototype 아래면 상대 경로). 그래야 .d 의존성 파일의 목표 이름과 OBJECTS가 같은 경로를 가리킨다."""
        unit = self.dir / "unit.mk"
        unit.write_text(UNIT_MAKEFILE, encoding="utf-8")
        env = dict(make_environ(), SALUS_UNIT_SOURCE=str(SOURCE), SALUS_UNIT_OUT=str(exe))
        return subprocess.run(["make", "-s", "-C", str(PROTOTYPE), "-f", "Makefile", "-f", str(unit),
                               f"BUILD_DIR={build_argument()}", "salus-frontend-unit"],
                              env=env, capture_output=True, text=True, timeout=300)

    def test_frontend_tables(self):
        self.check_build_directory()
        exe = self.dir / "frontend"
        build = self.make_unit(exe)
        hint = ""
        if "asan" in build.stderr or "ubsan" in build.stderr:
            hint = "\n새니타이저 빌드의 목적 파일이면 그 빌드의 CXXFLAGS를 환경 변수로 준다."
        self.assertEqual(build.returncode, 0, build.stdout + build.stderr + hint)
        result = subprocess.run([str(exe)], cwd=self.dir, capture_output=True, timeout=120)
        self.assertEqual((result.returncode, result.stdout.decode("utf-8"), result.stderr.decode("utf-8")),
                         (0, EXPECTED_STDOUT, ""))

    def test_pattern_header_with_native_compiler(self):
        # GCC가 만든 목적 파일과 무관하게 네이티브 런타임용 Clang에서도 공개 헤더를 읽는다.
        native_cxx = os.environ.get("SALUS_CLANGXX") or "clang++"
        self.assertIsNotNone(shutil.which(native_cxx), f"네이티브 C++ 컴파일러를 찾을 수 없다: {native_cxx}")
        exe = self.dir / "pattern"
        source = """\
#include "syntax.hpp"
#include <type_traits>

using salus::Pattern;
static_assert(std::is_aggregate_v<Pattern>);

int main() {
    const Pattern leaf{.kind = Pattern::Kind::Integer, .lo = 7, .hi = 7};
    const Pattern parent{.kind = Pattern::Kind::Variant, .fields = {{{}, leaf}}};
    return !Pattern{}.fields.empty() || !leaf.fields.empty() ||
           parent.fields.size() != 1 || parent.fields.front().pattern.lo != 7;
}
"""
        build = subprocess.run([native_cxx, "-std=c++20", "-I", str(PROTOTYPE), "-I", str(PROTOTYPE / "frontend"),
                                "-x", "c++", "-", "-o", str(exe)],
                               input=source, capture_output=True, text=True, timeout=60)
        self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
        run = subprocess.run([exe], capture_output=True, text=True, timeout=60)
        self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "", ""))

    def test_every_table_is_run(self):
        """frontend.cpp에 정의만 하고 돌지 않는 행 표가 없다. 행 표는 이 파일에서 정의한 구조체(행 형식)를 원소로 하는
        배열 선언이다: `행형식 이름[…]` 또는 `std::array<행형식, N> 이름`. 줄바꿈·공백의 위치, 배열 크기, `=` 유무, 앞의
        constexpr·static과 무관하게 찾는다. 행 표는 모두 범위 for(`for (const 행형식& row : 이름)`) 또는
        run_probes("이름", 이름)로 정확히 한 번 실행하고 그 밖에서는 이름을 쓰지 않는다. 요약 줄을 쓰는 Table·run_probes의
        이름은 EXPECTED_STDOUT의 요약 줄 이름과 같다. 실행한 표의 행 수는 test_frontend_tables가 요약 줄의 통과 건수로
        실행 시점에 고정한다(main에서 부르지 않는 표 묶음은 요약 줄이 없고, 표를 덜 돌면 건수가 다르다).
        보장하지 않는 것: 형식 별칭(using)·매크로로 선언했거나 이 파일 밖에서 정의한 형식의 배열은 행 표로 찾지 못한다.
        clang은 쓰지 않는 constexpr 배열을 -Wunused-const-variable로 경고하지만 GCC의 -Wall은 경고하지 않고, 빌드 경고는
        이 하네스의 실패 조건이 아니다. 선언·실행·사용 횟수는 주석과 문자열·문자 리터럴을 지운 텍스트에서 찾으므로 그 안의
        글자(진단 문자열 속 표 이름 등)는 세지 않는다. 요약 줄 이름만 주석을 지우고 문자열을 남긴 텍스트에서 읽는다."""
        literal = r"'(?:\\.|[^'\\\n])*'|\"(?:\\.|[^\"\\\n])*\"|//[^\n]*|/\*.*?\*/"
        text = SOURCE.read_text(encoding="utf-8")
        # 주석은 공백으로 바꾼다. with_strings는 문자열을 그대로 두고, code는 문자열·문자 리터럴을 ""로 바꾼다.
        with_strings = re.sub(literal, lambda m: m.group() if m.group()[0] in "'\"" else " ", text, flags=re.S)
        code = re.sub(literal, lambda m: '""' if m.group()[0] in "'\"" else " ", text, flags=re.S)
        names_in_strings = re.findall(r'(?:Table table|run_probes)\("(\w+)"', with_strings)
        row_types = "|".join(re.findall(r"\bstruct\s+(\w+)\s*\{", code))
        tables = (re.findall(rf"\b({row_types})\s+(\w+)\s*\[", code)
                  + re.findall(rf"\bstd\s*::\s*array\s*<\s*({row_types})\s*,[^>]*>\s*(\w+)", code))
        self.assertGreaterEqual(len(tables), 21)
        for row_type, name in tables:
            with self.subTest(name):
                uses = re.findall(rf"\bfor\s*\(\s*const\s+{row_type}\s*&\s*\w+\s*:\s*{name}\s*\)"
                                  rf"|\brun_probes\s*\(\s*\"\"\s*,\s*{name}\s*\)", code)
                self.assertEqual(len(uses), 1, "행 표는 범위 for 또는 run_probes로 정확히 한 번 실행한다")
                self.assertEqual(len(re.findall(rf"\b{name}\b", code)), 2, "정의와 실행 밖에서 이 표를 쓴다")
        summaries = [line.split(":")[0] for line in EXPECTED_STDOUT.splitlines()[:-1]]
        self.assertEqual(sorted(names_in_strings), sorted(summaries), "요약 줄을 쓰는 표 묶음과 EXPECTED_STDOUT이 다르다")


if __name__ == "__main__":
    # 첫 인수가 있는 파일이면 salus 실행 파일(그 디렉터리를 쓴다), 있는 디렉터리면 빌드 디렉터리다. 그 밖의 인수(시험 이름·
    # -k 등)는 unittest에 그대로 넘긴다. 첫 인수가 옵션이 아니고 경로 구분자가 들었는데 없는 경로면 시험 이름으로 넘기지
    # 않고(unittest의 AttributeError 대신) 이유를 말하고 멈춘다.
    if len(sys.argv) > 1 and (Path(sys.argv[1]).is_file() or Path(sys.argv[1]).is_dir()):
        target = Path(sys.argv.pop(1)).resolve()
        BUILD_DIR = target.parent if target.is_file() else target
    elif len(sys.argv) > 1 and not sys.argv[1].startswith("-") and "/" in sys.argv[1]:
        sys.exit(f"salus 실행 파일이나 빌드 디렉터리가 없다: {sys.argv[1]}")
    unittest.main(verbosity=2)
