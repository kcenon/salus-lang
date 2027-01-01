#!/usr/bin/env python3
"""처리계 시험 묶음을 이름으로 실행하고 결과를 구조로 모은다. tools/coverage.py와 tools/mutate.py가 같이 쓴다.

묶음은 처리계 실행 파일(또는 빌드 디렉터리)을 첫 인수로 받는 unittest 파일이다. 시험 파일을 그대로 실행하되,
이 파일을 `--boot`로 먼저 띄워 두 가지만 덧붙인다.

- 고른 시험만 돌리거나(include) 이름을 지정해 뺀다(exclude). 뺀 시험은 실행하지 않으므로 커버리지에도 들지 않는다.
- unittest의 결과(실행 수, 실패·오류의 시험 ID, 건너뜀과 사유)를 JSON 파일로 남긴다. 출력 문구를 해석하지 않는다.

시험 파일의 `if __name__ == "__main__":` 절이 인수를 읽는 방식은 바꾸지 않는다(runpy로 `__main__`으로 실행한다).
"""
import fnmatch
import json
import os
import runpy
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNNER = Path(__file__).resolve()
LOG_TAIL = 4000
# 실행 중인 묶음 프로세스다. 여러 스레드가 묶음을 돌릴 때 중단(kill_all)하려고 모은다.
_ACTIVE = set()
_ACTIVE_LOCK = threading.Lock()


class Suite:
    """시험 파일 하나다. arg는 첫 인수로 줄 것: "binary"(salus 실행 파일), "build_dir"(빌드 디렉터리), "env"(인수를
    받지 않고 환경 변수 SALUS_BIN으로 실행 파일 경로를 넘긴다), "none"(인수를 받지 않고 저장소의
    compiler/prototype/build/salus를 쓴다. 변이 작업 공간처럼 그 경로에 빌드가 있을 때만 쓴다)."""

    def __init__(self, name, path, arg="binary", build_env=False, slow=False):
        self.name, self.path, self.arg, self.build_env, self.slow = name, path, arg, build_env, slow


# 처리계 실행 파일의 경로를 인수로 받는 시험 묶음이다. 경로를 받지 않고 compiler/prototype/build/salus를 쓰는 묶음
# (tests/doc의 안내서·설계 예제, tests/m1, verify.py의 검수 사례)은 다른 빌드를 가리킬 수 없어 여기에 넣지 않았다.
SUITES = {suite.name: suite for suite in (
    # 프런트엔드 단위 시험은 빌드 디렉터리의 목적 파일과 링크한다. 그 빌드의 CXXFLAGS를 환경 변수로 받아야 한다.
    Suite("unit", "tests/unit/test_frontend.py", arg="build_dir", build_env=True),
    Suite("golden", "tests/prototype/test_frontend_golden.py"),
    Suite("diagnostics", "tests/prototype/test_diagnostics_catalog.py"),
    Suite("cli-contract", "tests/prototype/test_cli_contract.py"),
    Suite("declarative-sal-runner", "tests/prototype/test_declarative_sal_runner.py"),
    Suite("examples", "tests/prototype/test_examples.py"),
    Suite("claims", "tests/claims/test_claims.py"),
    Suite("g2-engines", "tests/g2/test_engines.py"),
    Suite("g2-parity", "tests/g2/test_engine_parity.py"),
    Suite("cli", "tests/prototype/test_cli.py", slow=True),
    Suite("cli-modules-fmt", "tests/prototype/test_cli_modules_fmt.py", slow=True),
    Suite("cli-repl", "tests/prototype/test_cli_repl.py", slow=True),
    Suite("cli-repl-native", "tests/prototype/test_cli_repl_native.py", slow=True),
    Suite("cli-debug-reload", "tests/prototype/test_cli_debug_reload.py", slow=True),
    Suite("cli-record-interrupted", "tests/prototype/test_cli_record_interrupted.py", slow=True),
    Suite("cli-lang-core", "tests/prototype/test_cli_lang_core.py", slow=True),
    Suite("cli-record-revision", "tests/prototype/test_cli_record_revision.py", slow=True),
    Suite("cli-record-resume", "tests/prototype/test_cli_record_resume.py", slow=True),
    Suite("cli-pkg-lock", "tests/prototype/test_cli_pkg_lock.py"),
    Suite("pkg-lock-imports", "tests/prototype/test_pkg_lock_imports.py"),
    Suite("cli-lsp", "tests/prototype/test_cli_lsp.py"),
    Suite("cli-sbom-provenance", "tests/prototype/test_cli_sbom_provenance.py"),
    Suite("cli-evidence-coverage", "tests/prototype/test_cli_evidence_coverage.py"),
    Suite("cli-seal-diagnostics", "tests/prototype/test_cli_seal_diagnostics.py"),
    Suite("cli-lint-safety-class", "tests/prototype/test_cli_lint_and_safety_class.py"),
    Suite("safety-class-phi-map", "tests/prototype/test_safety_class_and_phi_map.py", arg="env"),
    Suite("cli-extern-bindgen", "tests/prototype/test_cli_extern_bindgen.py"),
    Suite("nll-cross-feature", "tests/prototype/test_nll_and_cross_feature.py", arg="env"),
    Suite("local-disjoint-borrows", "tests/prototype/test_local_and_disjoint_borrows.py", arg="env"),
    Suite("scoped-async-borrow", "tests/prototype/test_scoped_async_borrow.py"),
    Suite("mut-borrow-params", "tests/prototype/test_mut_borrow_params.py", arg="env"),
    Suite("ref-returns", "tests/prototype/test_ref_returns_and_concept_check.py", arg="env"),
    Suite("semantic-units", "tests/prototype/test_semantic_units.py", arg="none"),
    Suite("units-display", "tests/prototype/test_units_display_entry.py"),
    Suite("integer-unit-convert", "tests/prototype/test_integer_unit_convert.py"),
    Suite("i64-arithmetic", "tests/prototype/test_i64_arithmetic.py"),
    Suite("u32-bitwise", "tests/prototype/test_u32_and_bitwise.py"),
    Suite("opus55-soundness", "tests/prototype/test_opus55_compiler_soundness.py", arg="env"),
    Suite("release-security", "tests/prototype/test_release_security.py"),
    Suite("build-autolink", "tests/prototype/test_build_autolink.py"),
    Suite("filesystem-io", "tests/prototype/test_filesystem_io.py"),
    Suite("process-env-time-io", "tests/prototype/test_process_env_time_io.py"),
    Suite("ergonomics-text-dx", "tests/prototype/test_ergonomics_text_dx.py"),
    Suite("general-net-and-stdlib", "tests/prototype/test_general_net_and_stdlib.py"),
    Suite("map-and-json", "tests/prototype/test_map_and_json.py"),
    Suite("stdlib-crypto-and-doc", "tests/prototype/test_stdlib_crypto_and_doc.py"),
    Suite("phase2c-box-vec-ptr-json", "tests/prototype/test_phase2c_box_vec_ptr_json.py", arg="env"),
    Suite("phase3-secret-phi-dogfooding", "tests/prototype/test_phase3_secret_phi_dogfooding.py", arg="env"),
    Suite("stdlib-tui", "tests/prototype/test_stdlib_tui.py"),
    Suite("phase4-tcb-coverage", "tests/prototype/test_phase4_tcb_coverage.py"),
    Suite("mir-precision-mode", "tests/prototype/test_mir_precision_mode.py"),
    Suite("wave2-claim-subscopes", "tests/prototype/test_wave2_claim_subscopes.py"),
    # UCUM 오라클과 시제품의 환산 대조다. 실행 파일 경로를 받지 않으므로 커버리지 측정에는 쓰지 못한다.
    Suite("m1-units", "tests/m1/test_unit_oracle.py", arg="none"),
)}


def rounded_percent(part, whole, digits):
    """part/whole의 백분율을 분수에서 한 번만 반올림한(사사오입) 정수 배수로 돌려준다. 단위는 10**-digits %다.
    이미 반올림한 값을 다시 반올림하면(80.2521 → 80.25 → 80.2) 자리 하나가 어긋날 수 있어 늘 분수에서 시작한다."""
    scaled, rest = divmod(100 * 10 ** digits * part, whole)
    return scaled + (1 if 2 * rest >= whole else 0)


def percent_value(part, whole, digits=2):
    """JSON에 남기는 백분율 수치다. whole이 0이면 None."""
    return rounded_percent(part, whole, digits) / 10 ** digits if whole else None


def percent_text(part, whole, digits=1):
    """보고서에 쓰는 백분율 문자열(`80.3%`)이다. whole이 0이면 `-`."""
    if not whole:
        return "-"
    value = rounded_percent(part, whole, digits)
    head, tail = divmod(value, 10 ** digits)
    return f"{head}.{tail:0{digits}d}%" if digits else f"{head}%"


def matches(qualified, patterns):
    """unittest -k와 같은 규칙이다. 와일드카드가 없는 패턴은 부분 문자열로 찾는다. qualified는 `클래스.메서드`다."""
    for pattern in patterns:
        if not any(ch in pattern for ch in "*?["):
            pattern = f"*{pattern}*"
        if fnmatch.fnmatchcase(qualified, pattern):
            return True
    return False


def boot(spec_path):
    """`suite_runner.py --boot SPEC`로 실행된다. SPEC의 시험 파일을 `__main__`으로 실행한다."""
    spec = json.loads(Path(spec_path).read_text(encoding="utf-8"))
    include, exclude = spec.get("include") or [], set(spec.get("exclude") or [])
    seen = {"excluded": [], "selected": 0}
    original_names = unittest.TestLoader.getTestCaseNames

    def names(self, case_class):
        chosen = []
        for name in original_names(self, case_class):
            qualified = f"{case_class.__name__}.{name}"
            if qualified in exclude:
                seen["excluded"].append(qualified)
            elif not include or qualified in include or matches(qualified, include):
                chosen.append(name)
        seen["selected"] += len(chosen)
        return chosen

    unittest.TestLoader.getTestCaseNames = names
    original_run = unittest.TextTestRunner.run

    def run(self, test):
        result = original_run(self, test)
        report = {
            "tests_run": result.testsRun,
            "failures": sorted(str(case) for case, _ in result.failures),
            "errors": sorted(str(case) for case, _ in result.errors),
            "unexpected_successes": sorted(str(case) for case in result.unexpectedSuccesses),
            "skipped": sorted([str(case), reason] for case, reason in result.skipped),
            "excluded": sorted(set(seen["excluded"])),
            "was_successful": result.wasSuccessful(),
        }
        Path(spec["report"]).write_text(json.dumps(report, ensure_ascii=False), encoding="utf-8")
        return result

    unittest.TextTestRunner.run = run
    sys.argv = [spec["path"], *spec["argv"]]
    runpy.run_path(spec["path"], run_name="__main__")


def target_argument(suite, binary):
    return str(binary.parent if suite.arg == "build_dir" else binary)


def classify(returncode, report, timed_out):
    """(status, detail). status는 passed·failed·error·timeout이다."""
    if timed_out:
        return "timeout", "시간 초과로 프로세스 묶음을 종료했다"
    if report is None:
        return "error", f"시험 결과 파일이 없다(종료 코드 {returncode}). 시험 파일이 unittest를 실행하지 못했다"
    if report["tests_run"] == 0:
        return "error", "실행된 시험이 0건이다(선택 조건이 어떤 시험과도 맞지 않았거나 묶음이 비었다)"
    if report["failures"] or report["errors"] or report["unexpected_successes"] or not report["was_successful"]:
        return "failed", None
    if returncode != 0:
        return "error", f"시험은 모두 통과했으나 종료 코드가 {returncode}이다"
    return "passed", None


def run_suite(suite, binary, *, root=ROOT, include=(), exclude=(), env=None, timeout=None, log=None):
    """묶음 하나를 실행해 결과 사전을 돌려준다. timeout이 지나면 프로세스 묶음 전체를 끝낸다."""
    with tempfile.TemporaryDirectory(prefix="salus-suite-") as tmp:
        spec_path, report_path = Path(tmp) / "spec.json", Path(tmp) / "report.json"
        sink_path = Path(log) if log else Path(tmp) / "output.log"
        spec = {"path": str(root / suite.path), "argv": [] if suite.arg in ("none", "env") else [target_argument(suite, binary)],
                "include": list(include), "exclude": list(exclude), "report": str(report_path)}
        spec_path.write_text(json.dumps(spec, ensure_ascii=False), encoding="utf-8")
        run_env = env
        if suite.arg == "env":
            run_env = dict(os.environ if env is None else env)
            run_env["SALUS_BIN"] = str(binary)
        argv = [sys.executable, "-IB", str(RUNNER), "--boot", str(spec_path)]
        started = time.monotonic()
        timed_out = False
        with open(sink_path, "wb") as sink:
            process = subprocess.Popen(argv, cwd=root, env=run_env, stdin=subprocess.DEVNULL, stdout=sink,
                                       stderr=subprocess.STDOUT, start_new_session=True)
            with _ACTIVE_LOCK:
                _ACTIVE.add(process)
            try:
                process.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                timed_out = True
                kill_group(process)
            except BaseException:
                kill_group(process)
                raise
            finally:
                with _ACTIVE_LOCK:
                    _ACTIVE.discard(process)
        seconds = round(time.monotonic() - started, 1)
        try:
            report = json.loads(report_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            report = None
        status, detail = classify(process.returncode, report, timed_out)
        log_tail = None
        if status != "passed" and sink_path.is_file():
            raw_text = sink_path.read_text(encoding="utf-8", errors="replace")
            tail = raw_text[-LOG_TAIL:].strip()
            if status == "error" and tail:
                detail = f"{detail}\n{tail}" if detail else tail
            if log:
                log_tail = raw_text[-LOG_TAIL:]
    result = {"suite": suite.name, "path": suite.path, "status": status, "returncode": process.returncode,
              "seconds": seconds, "include": list(include), "exclude": list(exclude)}
    if report is not None:
        result.update({key: report[key] for key in ("tests_run", "failures", "errors", "unexpected_successes",
                                                     "skipped", "excluded")})
    if detail:
        result["detail"] = detail
    if log_tail is not None:
        result["log_tail"] = log_tail
    return result


def kill_all():
    """실행 중인 모든 묶음의 프로세스 묶음을 끝낸다(다른 스레드가 기다리던 wait가 돌아온다)."""
    with _ACTIVE_LOCK:
        processes = list(_ACTIVE)
    for process in processes:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass


def kill_group(process):
    """시험이 띄운 처리계와 손자 프로세스까지 끝낸다."""
    try:
        os.killpg(process.pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass
    process.wait()


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--boot":
        boot(sys.argv[2])
    else:
        sys.exit("내부용이다: suite_runner.py --boot SPEC.json (tools/coverage.py, tools/mutate.py가 부른다)")
