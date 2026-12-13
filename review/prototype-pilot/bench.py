"""로컬 인간 진단 파일럿을 위한 평가 하네스다.

이 모듈에는 명령줄 인터페이스가 없다. 파일럿 실행기는 다음을 호출한다.

``prepare() -> dict[str, str]``
    실제 Salus 프로토타입 컴파일러
    (``make -C compiler/prototype BUILD_DIR=build``, 결과물 ``compiler/prototype/build/salus``)와 고정된 Rust
    비교 크레이트(``cargo build --locked``)를 빌드하고, Cargo가 보고한 정확한
    산출물을 기록하며, 두 툴체인이 실제로 동작하는지 확인한다. 반환된
    딕셔너리에는 절대 경로만 들어 있으며 직렬화할 수 있다.
    ``PATH``에서 찾은 도구는 자기 이름을 유지한다(rustup 프록시 같은 심볼릭 링크는
    ``argv[0]``에 따라 분기하므로 역참조하지 않는다). 평가에 쓰는
    rustc는 실제 ``<sysroot>/bin/rustc``이므로, 빌드에 쓴 임시
    ``RUSTUP_HOME``/``CARGO_HOME``/``PATH`` 설정을 제거한 뒤에도
    경로가 계속 동작한다.

``evaluate(toolchain, case, language, source, stage) -> (kind, stdout, stderr)``
    참가자의 ``source`` 뒤에 줄바꿈과 해당 사례의 ``public`` 또는 ``hidden`` ``main``을 붙인다.
    비공개 임시 디렉터리의 새 ``task.sal`` 또는 ``task.rs`` 파일에 결합한 소스를 쓴다.
    소스를 검사하거나 컴파일한 뒤 성공하면 실행한다.
    반환되는 ``kind``는 ``"ok"``, ``"compile_error"``, ``"runtime_error"`` 중 하나다.
    컴파일러 진단에서는 터미널 색상 코드만 제거한다.
    실행에 성공한 경우 ``stderr``에는 실행 중 프로그램이 직접 쓴 내용만 담는다.
    이때 컴파일러 경고는 제외한다.
    도구가 없거나 프로세스 시작에 실패하거나 컴파일러가 비정상 종료되면 :class:`RuntimeError`를 일으킨다.
    Salus 내부 오류는 종료 상태 2 또는 ``salus: internal error`` 메시지로 식별한다.
    이 내부 오류와 Rust 크레이트·라이브러리 누락, 링크 실패도 같은 예외로 처리한다.
    실험 환경에서 비롯된 오류를 참가자의 실패로 집계하지 않기 위해서다.
    함께 반환되는 ``stdout``에는 프로그램이 출력한 원문이 담긴다.

``matches(case, stage, stdout) -> bool``
    *stdout*이 ``expected_<stage>``에 대한 올바른 답인지 판정한다.
    ``"phi"``와 검토자용 ``"ownership"`` 사례에서는 텍스트가 동일해야 한다.  ``"unit"``과
    ``"frame"`` 사례에서는 두 텍스트 모두 ``"<number> <unit>\\n"`` 레코드의 나열이며,
    레코드 개수, 순서, 단위 기호가 동일해야 하고
    각 수는 유한하며 기댓값과
    ``math.isclose(rel_tol=1e-12, abs_tol=1e-12)`` 기준으로 일치해야 한다.  이는
    Rust ``uom`` 기준 구현의 부동소수점 표현 잡음을 허용한다.

이 모듈의 어떤 부분도 사례 데이터를 출력하거나 기록하지 않는다.  참조 해답과
숨겨진 main은 호출자에게 반환할 결과를 만드는 데에만 쓰인다.
"""

from __future__ import annotations

import json
import math
import os
import re
import shutil
import signal
import subprocess
import tempfile
import threading
from pathlib import Path
from typing import Dict, List, Mapping, Sequence, Tuple

__all__ = ["prepare", "evaluate", "matches"]

REPO_ROOT = Path(__file__).resolve().parents[2]
SALUS_DIR = REPO_ROOT / "compiler" / "prototype"
SALUS_BINARY = SALUS_DIR / "build" / "salus"
RUST_MANIFEST = REPO_ROOT / "review" / "prototype-rust" / "Cargo.toml"

COMPARISON_CRATE = "salus_comparison"
DEPENDENCY_CRATE = "uom"

BUILD_TIMEOUT = 1800.0  # 초 단위이며, 도구 체인의 첫 빌드는 느릴 수 있다
COMPILE_TIMEOUT = 120.0  # Salus 검사 또는 rustc 호출 한 번에 대한 초 단위 시간이다
RUN_TIMEOUT = 10.0  # 후보 실행 한 번에 대한 초 단위 시간이다

BUILD_OUTPUT_LIMIT = 64 * 1024 * 1024
COMPILER_OUTPUT_LIMIT = 4 * 1024 * 1024
RUN_OUTPUT_LIMIT = 1024 * 1024

LANGUAGES = ("salus", "rust")
STAGES = ("public", "hidden")
TOOLCHAIN_KEYS = ("salus", "rustc", "linker", "salus_comparison", "uom", "dependency_dir")

_ANSI_ESCAPE = re.compile(r"\x1b\[[0-?]*[ -/]*[@-~]")
_RUST_SMOKE_PROGRAM = 'use salus_comparison as _;\n\nfn main() {\n    println!("ready");\n}\n'
_TIMEOUT_NOTE = f"\n[bench] execution exceeded the {RUN_TIMEOUT:.0f} s time limit\n"
_OVERFLOW_NOTE = f"\n[bench] execution exceeded the {RUN_OUTPUT_LIMIT}-byte output limit\n"

_SALUS_INTERNAL_ERROR = "salus: internal error"
_SALUS_INTERNAL_STATUS = 2

# 참가자 오류가 아니라 망가진 도구 체인을 나타내는 rustc 진단이다.
_RUST_INFRA_ERROR = re.compile(
    r"^error\[E0(?:460|461|462|464|514|519|523|786)\]"
    r"|^error\[E0463\]: can't find crate for `(?:std|core|alloc|salus_comparison|uom)`"
    r"|^error\[E0463\]: can't find crate for `[^`]+` which `"
    r"|^error: extern location for \S+ does not exist"
    r"|^error: linking with `"
    r"|^error: linker `[^`]*` not found"
    r"|could not exec the linker"
    r"|^error: could not find native static library"
    r"|^error: (?:couldn't create a temp dir|could not write output|failed to write)"
    r"|^error: rustup\b|rustup could not choose a version"
    r"|error while loading shared libraries|^dyld(?:\[\d+\])?: "
    r"|^error: the compiler unexpectedly panicked",
    re.MULTILINE,
)


# --------------------------------------------------------------------------
# 프로세스 실행
# --------------------------------------------------------------------------


class _Completed:
    """제한된 하위 프로세스 실행의 결과이다."""

    __slots__ = ("returncode", "stdout", "stderr", "timed_out", "overflowed")

    def __init__(self, returncode: int, stdout: bytes, stderr: bytes, timed_out: bool, overflowed: bool) -> None:
        self.returncode = returncode
        self.stdout = stdout
        self.stderr = stderr
        self.timed_out = timed_out
        self.overflowed = overflowed


# 컴파일 제한 시간이 지나면 자식까지 정리한다. 다음 참가자 과제의 시간 측정에 이전 실행이 남지 않도록 한다.
def _kill_group(proc: "subprocess.Popen[bytes]") -> None:
    try:
        os.killpg(proc.pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass
    except OSError:
        try:
            proc.kill()
        except OSError:
            pass


def _run(argv: Sequence[str], *, cwd: Path, env: Mapping[str, str], timeout: float, limit: int) -> _Completed:
    """*argv*를 셸 없이 실행하며, 경과 시간과 캡처된 출력을 제한한다.

    자식은 자체 프로세스 그룹을 받으므로 시간 초과나 과도한 출력이 발생하면
    그룹 전체를 종료한다.  시작할 수 없는 프로세스는 RuntimeError를 발생시킨다.
    """
    try:
        proc = subprocess.Popen(
            list(argv),
            cwd=str(cwd),
            env=dict(env),
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            start_new_session=True,
        )
    except OSError as exc:
        raise RuntimeError(f"could not start {argv[0]}: {exc}") from exc

    overflow = threading.Event()
    buffers = (bytearray(), bytearray())

    def pump(stream, buffer: bytearray) -> None:
        try:
            while True:
                chunk = stream.read1(65536)
                if not chunk:
                    break
                room = limit - len(buffer)
                if room > 0:
                    buffer.extend(chunk[:room])
                if len(chunk) > room:
                    overflow.set()
                    _kill_group(proc)
                    break
        finally:
            stream.close()

    readers = [
        threading.Thread(target=pump, args=(proc.stdout, buffers[0]), daemon=True),
        threading.Thread(target=pump, args=(proc.stderr, buffers[1]), daemon=True),
    ]
    for reader in readers:
        reader.start()

    timed_out = False
    try:
        proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out = True
    finally:
        # 자식이 자기 그룹에 남겨 둔 실행 중인 것도 정리한다.
        _kill_group(proc)
        proc.wait()
        for reader in readers:
            reader.join(timeout=5.0)

    return _Completed(proc.returncode, bytes(buffers[0]), bytes(buffers[1]), timed_out, overflow.is_set())


def _text(data: bytes) -> str:
    return data.decode("utf-8", errors="replace")


def _diagnostic_text(data: bytes) -> str:
    return _ANSI_ESCAPE.sub("", _text(data))


def _tail(data: bytes, size: int = 4000) -> str:
    text = _diagnostic_text(data).strip()
    return text if len(text) <= size else "..." + text[-size:]


def _tool_env(evaluation: bool = False) -> Dict[str, str]:
    """자식 프로세스용 환경으로, 색상을 끄고 사용 가능한 PATH를 둔다.

    평가용 자식에는 rustup/Cargo 홈 설정을 주지 않으므로, prepare()에서 한 검사가
    그 설정이 더는 존재하지 않는 이후 실행과 일치한다.
    """
    env = dict(os.environ)
    if evaluation:
        for key in list(env):
            if key.startswith("RUSTUP_") or key == "CARGO_HOME":
                del env[key]
    env.setdefault("PATH", os.defpath)
    env["NO_COLOR"] = "1"
    env["CLICOLOR"] = "0"
    env["CARGO_TERM_COLOR"] = "never"
    env["TERM"] = "dumb"
    return env


def _compile_step(description: str, argv: Sequence[str], cwd: Path, env: Mapping[str, str]) -> _Completed:
    """컴파일러 단계를 실행하며, 시간 초과·넘침·시그널은 인프라 결함으로 본다."""
    result = _run(argv, cwd=cwd, env=env, timeout=COMPILE_TIMEOUT, limit=COMPILER_OUTPUT_LIMIT)
    if result.timed_out:
        raise RuntimeError(f"{description} timed out after {COMPILE_TIMEOUT:.0f} s")
    if result.overflowed:
        raise RuntimeError(f"{description} produced more output than the harness accepts")
    if result.returncode < 0:
        raise RuntimeError(f"{description} was terminated by signal {-result.returncode}")
    return result


def _build_step(description: str, argv: Sequence[str], cwd: Path, env: Mapping[str, str]) -> _Completed:
    result = _run(argv, cwd=cwd, env=env, timeout=BUILD_TIMEOUT, limit=BUILD_OUTPUT_LIMIT)
    if result.timed_out:
        raise RuntimeError(f"{description} timed out after {BUILD_TIMEOUT:.0f} s")
    if result.overflowed:
        raise RuntimeError(f"{description} produced more output than the harness accepts")
    if result.returncode != 0:
        raise RuntimeError(
            f"{description} failed with exit status {result.returncode}:\n{_tail(result.stderr or result.stdout)}"
        )
    return result


def _require_executable(name: str) -> str:
    """PATH에서 찾은 *name*의 절대 경로를 심볼릭 링크를 유지한 채 반환한다(rustup 프록시는 argv[0]을 쓴다)."""
    found = shutil.which(name)
    if found is None:
        raise RuntimeError(f"required tool {name!r} was not found on PATH")
    return os.path.abspath(found)


def _is_executable_file(path: Path) -> bool:
    return path.is_file() and os.access(str(path), os.X_OK)


# --------------------------------------------------------------------------
# prepare()
# --------------------------------------------------------------------------


def _build_salus(env: Mapping[str, str]) -> Path:
    make = _require_executable("make")
    # 명령줄의 BUILD_DIR이 주변 환경의 BUILD_DIR보다 우선하므로, 아래에서 검사하는
    # 바이너리는 이번 빌드가 방금 만든 것이다.
    _build_step(
        "make -C compiler/prototype BUILD_DIR=build",
        [make, "-C", str(SALUS_DIR), "BUILD_DIR=build"],
        REPO_ROOT,
        env,
    )
    if not _is_executable_file(SALUS_BINARY):
        raise RuntimeError(f"Salus compiler binary not found after build: {SALUS_BINARY}")
    return SALUS_BINARY


def _resolve_rustc(env: Mapping[str, str]) -> Path:
    """PATH의 rustc(rustup 프록시일 수 있다)에 sysroot를 물어 그곳의 실제 rustc를 사용한다."""
    proxy = _require_executable("rustc")
    result = _run(
        [proxy, "--print", "sysroot"], cwd=RUST_MANIFEST.parent, env=env, timeout=BUILD_TIMEOUT, limit=COMPILER_OUTPUT_LIMIT
    )
    if result.timed_out or result.overflowed or result.returncode != 0:
        raise RuntimeError(f"`{proxy} --print sysroot` failed:\n{_tail(result.stderr)}")
    sysroot = _text(result.stdout).strip()
    if not sysroot or not os.path.isabs(sysroot):
        raise RuntimeError(f"`{proxy} --print sysroot` returned an unusable path: {sysroot!r}")
    real = Path(os.path.abspath(os.path.join(sysroot, "bin", "rustc")))
    if not _is_executable_file(real):
        raise RuntimeError(f"rustc not found in sysroot: {real}")
    if Path(os.path.realpath(real)).name == "rustup":
        raise RuntimeError(f"sysroot rustc is still a rustup proxy: {real}")
    return real


def _build_comparison_crate(env: Mapping[str, str], rustc: Path) -> Tuple[Path, Path, Tuple[Path, ...]]:
    """Cargo가 보고한 비교용 rlib와 의존 rlib들의 디렉터리를 돌려준다."""
    if not RUST_MANIFEST.is_file():
        raise RuntimeError(f"Rust comparison manifest not found: {RUST_MANIFEST}")
    cargo = _require_executable("cargo")
    build_env = dict(env)
    build_env["RUSTC"] = str(rustc)  # 평가에 쓰는 것과 정확히 같은 rustc로 빌드한다
    build_env.pop("RUSTC_WRAPPER", None)
    build_env.pop("RUSTC_WORKSPACE_WRAPPER", None)
    result = _build_step(
        "cargo build of the Rust comparison crate",
        [cargo, "build", "--locked", "--message-format=json", "--manifest-path", str(RUST_MANIFEST)],
        RUST_MANIFEST.parent,
        build_env,
    )

    rlibs: Dict[str, Path] = {}
    dependency_dirs = set()
    succeeded = False
    for line in _text(result.stdout).splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            message = json.loads(line)
        except ValueError:
            continue
        if message.get("reason") == "build-finished":
            succeeded = bool(message.get("success"))
        elif message.get("reason") == "compiler-artifact":
            target = message.get("target") or {}
            name = str(target.get("name", "")).replace("-", "_")
            if not any(kind in ("lib", "rlib") for kind in target.get("kind") or ()):
                continue
            for filename in message.get("filenames") or ():
                if filename.endswith(".rlib"):
                    library = Path(os.path.abspath(filename))
                    if name in (COMPARISON_CRATE, DEPENDENCY_CRATE):
                        rlibs[name] = library
                    if name != COMPARISON_CRATE:
                        dependency_dirs.add(library.parent)

    if not succeeded:
        raise RuntimeError("cargo did not report a successful build")
    for name in (COMPARISON_CRATE, DEPENDENCY_CRATE):
        if name not in rlibs or not rlibs[name].is_file():
            raise RuntimeError(f"cargo did not produce a {name} rlib")
    return rlibs[COMPARISON_CRATE], rlibs[DEPENDENCY_CRATE], tuple(sorted(dependency_dirs))


def _verify_rust(toolchain: Mapping[str, str]) -> None:
    tools = _validated_toolchain(toolchain)
    with tempfile.TemporaryDirectory(prefix="salus-pilot-") as tmp:
        kind, stdout, stderr = _evaluate_rust(tools, Path(tmp), _RUST_SMOKE_PROGRAM)
    if kind != "ok" or stdout != "ready\n":
        raise RuntimeError(f"Rust comparison baseline is not runnable ({kind}):\n{stderr.strip()[-4000:]}")


def prepare() -> Dict[str, str]:
    """두 도구 체인을 빌드하고 검증된 도구의 절대 경로를 반환한다."""
    env = _tool_env()
    salus = _build_salus(env)
    rustc = _resolve_rustc(env)
    linker = _require_executable("cc")
    comparison_rlib, uom_rlib, dependency_dirs = _build_comparison_crate(env, rustc)

    toolchain = {
        "salus": str(salus),
        "rustc": str(rustc),
        "linker": linker,
        "salus_comparison": str(comparison_rlib),
        "uom": str(uom_rlib),
        "dependency_dir": str(uom_rlib.parent),
    }
    # 이전 스터디의 단일 의존 경로를 그대로 읽는다. 추가 디렉터리도 각각 절대 경로로 저장한다.
    additional = (directory for directory in dependency_dirs if directory != uom_rlib.parent)
    toolchain.update((f"dependency_dir_{number}", str(directory)) for number, directory in enumerate(additional, 2))
    _verify_rust(toolchain)
    return toolchain


# --------------------------------------------------------------------------
# evaluate()
# --------------------------------------------------------------------------


# 준비 단계에서 확인한 실행 파일과 평가에 쓰는 도구를 연결한다. 도구 문제는 참가자의 오답과 구별해야 한다.
def _validated_toolchain(toolchain: Mapping[str, str]) -> Dict[str, Path]:
    if not isinstance(toolchain, Mapping):
        raise RuntimeError("toolchain must be the dictionary returned by prepare()")
    tools: Dict[str, Path] = {}
    extra_dirs = sorted(key for key in toolchain if isinstance(key, str) and re.fullmatch(r"dependency_dir_[0-9]+", key))
    for key in (*TOOLCHAIN_KEYS, *extra_dirs):
        value = toolchain.get(key)
        if not isinstance(value, str) or not value:
            raise RuntimeError(f"toolchain entry {key!r} is missing")
        path = Path(value)
        if not path.is_absolute():
            raise RuntimeError(f"toolchain entry {key!r} is not an absolute path")
        if key == "dependency_dir" or key in extra_dirs:
            if not path.is_dir():
                raise RuntimeError(f"toolchain dependency directory does not exist: {path}")
        elif key in ("salus_comparison", "uom"):
            if not path.is_file():
                raise RuntimeError(f"toolchain {key} rlib does not exist: {path}")
        elif not _is_executable_file(path):
            raise RuntimeError(f"toolchain tool {key!r} is not an executable file: {path}")
        tools[key] = path
    if tools["uom"].parent != tools["dependency_dir"]:
        raise RuntimeError("toolchain uom rlib is not inside the dependency directory")
    return tools


def _stage_main(case: Mapping[str, object], language: str, stage: str) -> str:
    if not isinstance(case, Mapping):
        raise RuntimeError("case must be a dictionary")
    entry = case.get(language)
    if not isinstance(entry, Mapping):
        raise RuntimeError(f"case {case.get('id', '?')} has no {language} entry")
    main = entry.get(stage)
    if not isinstance(main, str):
        raise RuntimeError(f"case {case.get('id', '?')} has no {language} {stage} main")
    return main


def _write_source(path: Path, program: str) -> None:
    try:
        with open(path, "w", encoding="utf-8", newline="") as handle:
            handle.write(program)
    except OSError as exc:
        raise RuntimeError(f"cannot write {path.name}: {exc}") from exc


def _execution_result(result: _Completed, compile_stderr: str) -> Tuple[str, str, str]:
    """컴파일러를 통과한 후보 실행을 분류한다.

    성공한 실행은 프로그램 자체의 stderr만 반환하고, 실패한 경우에는
    그 앞에 컴파일러의 stderr를 유지한다.
    """
    stdout = _text(result.stdout)
    runtime_stderr = _text(result.stderr)
    if result.timed_out:
        note = _TIMEOUT_NOTE
    elif result.overflowed:
        note = _OVERFLOW_NOTE
    elif result.returncode == 0:
        return "ok", stdout, runtime_stderr
    else:
        note = ""
    return "runtime_error", stdout, compile_stderr + runtime_stderr + note


def _check_salus_fault(step: str, result: _Completed) -> None:
    """Salus 드라이버 결함에 대해서는 어떤 진단이 함께 오든 예외를 발생시킨다."""
    if _SALUS_INTERNAL_ERROR in _diagnostic_text(result.stdout + b"\n" + result.stderr):
        raise RuntimeError(f"salus {step} reported an internal error:\n{_tail(result.stderr or result.stdout)}")
    if result.timed_out or result.overflowed:
        return
    if result.returncode == _SALUS_INTERNAL_STATUS:
        raise RuntimeError(f"salus {step} failed with internal status 2:\n{_tail(result.stderr or result.stdout)}")
    if result.returncode < 0:
        raise RuntimeError(f"salus {step} was terminated by signal {-result.returncode}")


def _evaluate_salus(tools: Mapping[str, Path], workdir: Path, program: str) -> Tuple[str, str, str]:
    source = workdir / "task.sal"
    _write_source(source, program)
    env = _tool_env(evaluation=True)
    salus = str(tools["salus"])

    check = _compile_step("salus check", [salus, "check", source.name], workdir, env)
    _check_salus_fault("check", check)
    if check.returncode != 0:
        if not check.stdout.strip() and not check.stderr.strip():
            raise RuntimeError(f"salus check failed with exit status {check.returncode} without any diagnostics")
        return "compile_error", _diagnostic_text(check.stdout), _diagnostic_text(check.stderr)

    run = _run([salus, "run", source.name], cwd=workdir, env=env, timeout=RUN_TIMEOUT, limit=RUN_OUTPUT_LIMIT)
    _check_salus_fault("run", run)
    return _execution_result(run, _diagnostic_text(check.stderr))


def _rustc_command(tools: Mapping[str, Path], source: Path, output: Path) -> List[str]:
    return [
        str(tools["rustc"]),
        "--edition=2021",
        "--crate-name",
        "pilot_case",
        "--crate-type",
        "bin",
        "--color=never",
        "--extern",
        f"{COMPARISON_CRATE}={tools['salus_comparison']}",
        *(f"-Ldependency={directory}" for key, directory in tools.items() if key.startswith("dependency_dir")),
        "-C",
        f"linker={tools['linker']}",
        "-o",
        str(output),
        source.name,
    ]


def _evaluate_rust(tools: Mapping[str, Path], workdir: Path, program: str) -> Tuple[str, str, str]:
    source = workdir / "task.rs"
    binary = workdir / "task"
    _write_source(source, program)
    env = _tool_env(evaluation=True)

    compiled = _compile_step("rustc", _rustc_command(tools, source, binary), workdir, env)
    stderr = _diagnostic_text(compiled.stderr)
    if compiled.returncode != 0:
        if _RUST_INFRA_ERROR.search(stderr) or _RUST_INFRA_ERROR.search(_diagnostic_text(compiled.stdout)):
            raise RuntimeError(f"rustc toolchain fault (crate, library or linker):\n{_tail(compiled.stderr)}")
        if compiled.returncode != 1:
            # 101은 내부 컴파일러 오류이며, 다른 상태는 일반적인 실패가 아니다.
            raise RuntimeError(f"rustc failed with exit status {compiled.returncode}:\n{_tail(compiled.stderr)}")
        if "error" not in stderr:
            raise RuntimeError(f"rustc failed without any error diagnostics:\n{_tail(compiled.stderr)}")
        # 진단과 함께 나오는 종료 상태 1은 rustc의 일반적인 "컴파일 실패" 상태이다.
        return "compile_error", _diagnostic_text(compiled.stdout), stderr
    if not _is_executable_file(binary):
        raise RuntimeError("rustc reported success but produced no executable")

    run = _run([str(binary)], cwd=workdir, env=env, timeout=RUN_TIMEOUT, limit=RUN_OUTPUT_LIMIT)
    return _execution_result(run, stderr)


def evaluate(
    toolchain: Dict[str, str],
    case: Dict[str, object],
    language: str,
    source: str,
    stage: str,
) -> Tuple[str, str, str]:
    """후보 하나를 검사하거나 컴파일하고 실행하여 ``(kind, stdout, stderr)``를 반환한다."""
    if language not in LANGUAGES:
        raise RuntimeError(f"unsupported language {language!r}; expected one of {LANGUAGES}")
    if stage not in STAGES:
        raise RuntimeError(f"unsupported stage {stage!r}; expected one of {STAGES}")
    if not isinstance(source, str):
        raise RuntimeError("source must be a string")
    tools = _validated_toolchain(toolchain)
    program = source + "\n" + _stage_main(case, language, stage)

    try:
        workspace = tempfile.TemporaryDirectory(prefix="salus-pilot-")
    except OSError as exc:
        raise RuntimeError(f"cannot create a temporary directory: {exc}") from exc
    with workspace as tmp:
        workdir = Path(tmp)
        if language == "salus":
            return _evaluate_salus(tools, workdir, program)
        return _evaluate_rust(tools, workdir, program)


# --------------------------------------------------------------------------
# matches()
# --------------------------------------------------------------------------

QUANTITY_DOMAINS = ("unit", "frame")
EXACT_DOMAINS = ("phi", "ownership")
REL_TOL = 1e-12
ABS_TOL = 1e-12

# 부호 있는 ASCII 십진/과학 표기 수 하나, 공백 하나, 단위 기호 하나이다.
_RECORD = re.compile(r"([+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?) (\S+)", re.ASCII)


def _records(text: str) -> "List[Tuple[float, str]] | None":
    """줄바꿈으로 끝나는 ``<number> <unit>`` 레코드를 파싱하며, 형식이 잘못되면 None을 반환한다."""
    if text == "":
        return []
    if not text.endswith("\n"):
        return None
    records = []
    for line in text[:-1].split("\n"):
        match = _RECORD.fullmatch(line)
        if match is None:
            return None
        value = float(match.group(1))
        if not math.isfinite(value):
            return None
        records.append((value, match.group(2)))
    return records


# 성공 종료 외에도 표준 출력과 감사·진단의 형식을 과제 기준에 대조한다. 숫자만 맞고 단위나 행 순서가 틀린 답을 걸러낸다.
def matches(case: Dict[str, object], stage: str, stdout: str) -> bool:
    """*stdout*이 사례의 *stage*에 대한 올바른 답인지 반환한다."""
    if stage not in STAGES:
        raise RuntimeError(f"unsupported stage {stage!r}; expected one of {STAGES}")
    if not isinstance(case, Mapping):
        raise RuntimeError("case must be a dictionary")
    expected = case.get(f"expected_{stage}")
    if not isinstance(expected, str):
        raise RuntimeError(f"case {case.get('id', '?')} has no expected_{stage}")
    if not isinstance(stdout, str):
        return False

    domain = case.get("domain")
    if domain in EXACT_DOMAINS:
        return stdout == expected
    if domain not in QUANTITY_DOMAINS:
        raise RuntimeError(f"case {case.get('id', '?')} has unsupported domain {domain!r}")

    wanted = _records(expected)
    if wanted is None:
        raise RuntimeError(f"case {case.get('id', '?')} has malformed expected_{stage}")
    actual = _records(stdout)
    if actual is None or len(actual) != len(wanted):
        return False
    return all(
        unit == want_unit and math.isclose(value, want_value, rel_tol=REL_TOL, abs_tol=ABS_TOL)
        for (value, unit), (want_value, want_unit) in zip(actual, wanted)
    )
