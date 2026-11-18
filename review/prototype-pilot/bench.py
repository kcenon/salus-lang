"""Evaluation harness for the local human diagnostics pilot.

This module has no command-line interface.  The pilot runner calls:

``prepare() -> dict[str, str]``
    Builds the real Salus prototype compiler
    (``make -C compiler/prototype BUILD_DIR=build``, producing ``compiler/prototype/build/salus``) and the pinned Rust
    comparison crate (``cargo build --locked``), records the exact artifacts
    reported by Cargo, and checks that both toolchains really work.  The
    returned dictionary contains only absolute paths and can be serialised.
    Tools found on ``PATH`` keep their own name (symlinks such as rustup
    proxies are not dereferenced, because they dispatch on ``argv[0]``); the
    rustc used for evaluation is the real ``<sysroot>/bin/rustc``, so the
    paths keep working after the temporary ``RUSTUP_HOME``/``CARGO_HOME``/
    ``PATH`` settings used for the build are removed.

``evaluate(toolchain, case, language, source, stage) -> (kind, stdout, stderr)``
    Appends a newline and the case's ``public`` or ``hidden`` ``main`` to the
    participant ``source``, writes the result to a fresh ``task.sal`` or
    ``task.rs`` in a private temporary directory, then checks/compiles it and
    runs it if that succeeds.  ``kind`` is ``"ok"``, ``"compile_error"`` or
    ``"runtime_error"``.  Native compiler diagnostics are returned unchanged
    except for removing terminal colour codes.  After a successful run the
    returned stderr is the program's own stderr only (compiler warnings are
    not included).  A missing tool, a process that fails to start, a compiler
    crash, a Salus internal error (exit status 2 or ``salus: internal
    error``), a missing Rust crate/library or a linker failure raises
    :class:`RuntimeError`.  Such faults are never reported as participant
    errors.  The returned stdout is the program's native output, unmodified.

``matches(case, stage, stdout) -> bool``
    Decides whether *stdout* is a correct answer for ``expected_<stage>``.
    For ``"phi"`` cases the text must be identical.  For ``"unit"`` and
    ``"frame"`` cases both texts are sequences of ``"<number> <unit>\\n"``
    records; the record count, order and unit symbols must be identical and
    each number must be finite and agree with the expected one to
    ``math.isclose(rel_tol=1e-12, abs_tol=1e-12)``.  This tolerates the
    floating-point representation noise of the Rust ``uom`` baseline.

Nothing in this module prints or logs case data.  Reference solutions and
hidden mains are used only to produce the result returned to the caller.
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

BUILD_TIMEOUT = 1800.0  # seconds; first builds of the toolchains may be slow
COMPILE_TIMEOUT = 120.0  # seconds for one Salus check or rustc invocation
RUN_TIMEOUT = 10.0  # seconds for one candidate execution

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

# rustc diagnostics that indicate a broken toolchain, not a participant error.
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
# Process execution
# --------------------------------------------------------------------------


class _Completed:
    """Result of a bounded subprocess run."""

    __slots__ = ("returncode", "stdout", "stderr", "timed_out", "overflowed")

    def __init__(self, returncode: int, stdout: bytes, stderr: bytes, timed_out: bool, overflowed: bool) -> None:
        self.returncode = returncode
        self.stdout = stdout
        self.stderr = stderr
        self.timed_out = timed_out
        self.overflowed = overflowed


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
    """Run *argv* without a shell, bounding wall time and captured output.

    The child gets its own process group so that a timeout or too much output
    kills the whole group.  A process that cannot be started raises RuntimeError.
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
        # Also clean up anything the child left running in its group.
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
    """Environment for child processes: no colour, and a usable PATH.

    Evaluation children get no rustup/Cargo home settings, so the checks made
    in prepare() match later runs where those settings no longer exist.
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
    """Run a compiler step; timeouts, overflow and signals are infrastructure faults."""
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
    """Absolute path of *name* on PATH, keeping symlinks (rustup proxies use argv[0])."""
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
    # Command-line BUILD_DIR overrides any ambient BUILD_DIR, so the binary
    # checked below is the one this build just produced.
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
    """Ask the rustc on PATH (possibly a rustup proxy) for its sysroot and use the real rustc there."""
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


def _build_comparison_crate(env: Mapping[str, str], rustc: Path) -> Tuple[Path, Path]:
    """Build the comparison crate; return the Cargo-reported rlibs of it and of uom."""
    if not RUST_MANIFEST.is_file():
        raise RuntimeError(f"Rust comparison manifest not found: {RUST_MANIFEST}")
    cargo = _require_executable("cargo")
    build_env = dict(env)
    build_env["RUSTC"] = str(rustc)  # build with exactly the rustc used for evaluation
    build_env.pop("RUSTC_WRAPPER", None)
    build_env.pop("RUSTC_WORKSPACE_WRAPPER", None)
    result = _build_step(
        "cargo build of the Rust comparison crate",
        [cargo, "build", "--locked", "--message-format=json", "--manifest-path", str(RUST_MANIFEST)],
        RUST_MANIFEST.parent,
        build_env,
    )

    rlibs: Dict[str, Path] = {}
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
            if name not in (COMPARISON_CRATE, DEPENDENCY_CRATE):
                continue
            if not any(kind in ("lib", "rlib") for kind in target.get("kind") or ()):
                continue
            for filename in message.get("filenames") or ():
                if filename.endswith(".rlib"):
                    rlibs[name] = Path(os.path.abspath(filename))

    if not succeeded:
        raise RuntimeError("cargo did not report a successful build")
    for name in (COMPARISON_CRATE, DEPENDENCY_CRATE):
        if name not in rlibs or not rlibs[name].is_file():
            raise RuntimeError(f"cargo did not produce a {name} rlib")
    return rlibs[COMPARISON_CRATE], rlibs[DEPENDENCY_CRATE]


def _verify_rust(toolchain: Mapping[str, str]) -> None:
    tools = _validated_toolchain(toolchain)
    with tempfile.TemporaryDirectory(prefix="salus-pilot-") as tmp:
        kind, stdout, stderr = _evaluate_rust(tools, Path(tmp), _RUST_SMOKE_PROGRAM)
    if kind != "ok" or stdout != "ready\n":
        raise RuntimeError(f"Rust comparison baseline is not runnable ({kind}):\n{stderr.strip()[-4000:]}")


def prepare() -> Dict[str, str]:
    """Build both toolchains and return absolute paths to the verified tools."""
    env = _tool_env()
    salus = _build_salus(env)
    rustc = _resolve_rustc(env)
    linker = _require_executable("cc")
    comparison_rlib, uom_rlib = _build_comparison_crate(env, rustc)

    toolchain = {
        "salus": str(salus),
        "rustc": str(rustc),
        "linker": linker,
        "salus_comparison": str(comparison_rlib),
        "uom": str(uom_rlib),
        "dependency_dir": str(uom_rlib.parent),
    }
    _verify_rust(toolchain)
    return toolchain


# --------------------------------------------------------------------------
# evaluate()
# --------------------------------------------------------------------------


def _validated_toolchain(toolchain: Mapping[str, str]) -> Dict[str, Path]:
    if not isinstance(toolchain, Mapping):
        raise RuntimeError("toolchain must be the dictionary returned by prepare()")
    tools: Dict[str, Path] = {}
    for key in TOOLCHAIN_KEYS:
        value = toolchain.get(key)
        if not isinstance(value, str) or not value:
            raise RuntimeError(f"toolchain entry {key!r} is missing")
        path = Path(value)
        if not path.is_absolute():
            raise RuntimeError(f"toolchain entry {key!r} is not an absolute path")
        if key == "dependency_dir":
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
    """Classify a candidate run that got past the compiler.

    A successful run returns only the program's own stderr; failures keep the
    compiler's stderr in front of it.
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
    """Raise for Salus driver faults, whatever diagnostics accompany them."""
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
        "-L",
        f"dependency={tools['dependency_dir']}",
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
            # 101 is an internal compiler error; other statuses are not ordinary failures.
            raise RuntimeError(f"rustc failed with exit status {compiled.returncode}:\n{_tail(compiled.stderr)}")
        if "error" not in stderr:
            raise RuntimeError(f"rustc failed without any error diagnostics:\n{_tail(compiled.stderr)}")
        # Exit status 1 with diagnostics is rustc's ordinary "compilation failed" status.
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
    """Check or compile and run one candidate, returning ``(kind, stdout, stderr)``."""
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
EXACT_DOMAINS = ("phi",)
REL_TOL = 1e-12
ABS_TOL = 1e-12

# One signed ASCII decimal/scientific number, one space, one unit symbol.
_RECORD = re.compile(r"([+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?) (\S+)", re.ASCII)


def _records(text: str) -> "List[Tuple[float, str]] | None":
    """Parse newline-terminated ``<number> <unit>`` records, or None if malformed."""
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


def matches(case: Dict[str, object], stage: str, stdout: str) -> bool:
    """Return whether *stdout* is a correct answer for the case's *stage*."""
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
