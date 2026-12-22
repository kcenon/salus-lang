#!/usr/bin/env python3
"""Compile, execute, and validate bounded C99/Salus product fuzz targets for G3 and G3b."""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SALUS = ROOT / "compiler/prototype/build/salus"
SCHEMA_VERSION = "salus.product-fuzz-evidence.v1"
DEFAULT_SEED = 20261210
DEFAULT_RUNS = 300
DEFAULT_MAX_TIME_SEC = 30
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")

RETIRED_PYTHON_MODELS = (
    "med_core",
    "med_hl7_fhir",
    "net_audit_policy",
    "med_dicom",
    "p4_pacs",
)


@dataclass(frozen=True)
class FuzzTargetSpec:
    name: str
    kind: str  # "c99_shim" or "sal_mir"
    source: str
    corpus_dir: str
    shim_source: str | None = None
    extra_cflags: tuple[str, ...] = ()
    extra_includes: tuple[str, ...] = ()
    needs_openssl: bool = False


SUITE_TARGETS: dict[str, tuple[FuzzTargetSpec, ...]] = {
    "g3": (
        FuzzTargetSpec(
            name="framing",
            kind="c99_shim",
            source="tests/fuzz/framing_fuzz.cc",
            corpus_dir="tests/fuzz/corpus/framing",
            shim_source="stdlib/salus/framing_shim.c",
        ),
        FuzzTargetSpec(
            name="tls_http",
            kind="c99_shim",
            source="tests/fuzz/tls_http_fuzz.cc",
            corpus_dir="tests/fuzz/corpus/tls_http",
            shim_source="stdlib/salus/tls_http_shim.c",
            extra_cflags=("-DSALUS_ENABLE_NET_FUZZ_HOOKS=1",),
            extra_includes=("tests/fuzz",),
            needs_openssl=True,
        ),
        FuzzTargetSpec(
            name="observability",
            kind="c99_shim",
            source="tests/fuzz/observability_fuzz.cc",
            corpus_dir="tests/fuzz/corpus/observability",
            shim_source="stdlib/salus/observability_shim.c",
        ),
        FuzzTargetSpec(
            name="sal_framing",
            kind="sal_mir",
            source="tests/fuzz/sal/framing_fuzz.cc",
            corpus_dir="tests/fuzz/corpus/sal_framing",
        ),
        FuzzTargetSpec(
            name="sal_hl7",
            kind="sal_mir",
            source="tests/fuzz/sal/hl7_fuzz.cc",
            corpus_dir="tests/fuzz/corpus/sal_hl7",
        ),
        FuzzTargetSpec(
            name="sal_fhir",
            kind="sal_mir",
            source="tests/fuzz/sal/fhir_fuzz.cc",
            corpus_dir="tests/fuzz/corpus/sal_fhir",
        ),
    ),
    "g3b": (
        FuzzTargetSpec(
            name="pacs_bridge",
            kind="c99_shim",
            source="tests/fuzz/pacs_bridge_fuzz.cc",
            corpus_dir="tests/fuzz/corpus/pacs_bridge",
            shim_source="stdlib/salus/pacs_bridge_shim.c",
            extra_cflags=("-DSALUS_PACS_NO_TLS=1",),
        ),
        FuzzTargetSpec(
            name="framing",
            kind="c99_shim",
            source="tests/fuzz/framing_fuzz.cc",
            corpus_dir="tests/fuzz/corpus/framing",
            shim_source="stdlib/salus/framing_shim.c",
        ),
    ),
}

STANDALONE_DRIVER_CPP = """\
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int main(int argc, char** argv) {
    if (argc >= 2 && std::filesystem::is_directory(argv[1])) {
        std::vector<std::filesystem::path> entries;
        for (const auto& entry : std::filesystem::directory_iterator(argv[1])) {
            if (entry.is_regular_file()) entries.push_back(entry.path());
        }
        std::sort(entries.begin(), entries.end());
        for (const auto& p : entries) {
            std::ifstream in(p, std::ios::binary);
            std::vector<uint8_t> buf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            LLVMFuzzerTestOneInput(buf.data(), buf.size());
        }
    }
    const uint8_t empty[1] = {0};
    LLVMFuzzerTestOneInput(empty, 0);
    int runs = 64;
    if (argc >= 3) {
        runs = std::atoi(argv[2]);
        if (runs < 0) runs = 0;
    }
    uint64_t state = 0x9e3779b97f4a7c15ULL;
    if (argc >= 4) {
        unsigned long long s = std::strtoull(argv[3], nullptr, 10);
        if (s != 0ULL) state ^= static_cast<uint64_t>(s);
    }
    for (int i = 0; i < runs; ++i) {
        size_t len = static_cast<size_t>((i % 96) + 4);
        std::vector<uint8_t> buf(len);
        for (size_t j = 0; j < len; ++j) {
            state ^= state >> 12;
            state ^= state << 25;
            state ^= state >> 27;
            buf[j] = static_cast<uint8_t>((state * 0x2545F4914F6CDD1DULL) >> 56);
        }
        LLVMFuzzerTestOneInput(buf.data(), buf.size());
    }
    return 0;
}
"""


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def _find_tool(candidates: tuple[str | None, ...]) -> str | None:
    for item in candidates:
        if not item:
            continue
        p = shutil.which(item)
        if p:
            return p
        if Path(item).is_file() and os.access(item, os.X_OK):
            return item
    return None


def _find_openssl_flags() -> tuple[list[str], list[str]] | None:
    for prefix in ("/opt/homebrew/opt/openssl@3", "/usr/local/opt/openssl@3"):
        if (Path(prefix) / "include" / "openssl" / "ssl.h").is_file():
            return [f"-I{prefix}/include"], [f"-L{prefix}/lib", "-lssl", "-lcrypto"]
    pkg = shutil.which("pkg-config")
    if pkg:
        c = subprocess.run([pkg, "--cflags", "openssl"], capture_output=True, text=True, check=False)
        l = subprocess.run([pkg, "--libs", "openssl"], capture_output=True, text=True, check=False)
        if c.returncode == 0 and l.returncode == 0:
            return c.stdout.split(), l.stdout.split()
    if Path("/usr/include/openssl/ssl.h").is_file():
        return [], ["-lssl", "-lcrypto"]
    return None


def _probe_cxx_flag(cxx: str, flags: list[str], work: Path) -> bool:
    probe_cc = work / "probe_fuzz.cc"
    probe_bin = work / "probe_fuzz_bin"
    if any("fuzzer" in f for f in flags):
        probe_cc.write_text(
            '#include <cstddef>\n#include <cstdint>\n'
            'extern "C" int LLVMFuzzerTestOneInput(const uint8_t*, size_t) { return 0; }\n',
            encoding="utf-8",
        )
    else:
        probe_cc.write_text("int main() { return 0; }\n", encoding="utf-8")
    res = subprocess.run(
        [cxx, "-std=c++20", *flags, str(probe_cc), "-o", str(probe_bin)],
        capture_output=True,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        return False
    run_res = subprocess.run([str(probe_bin), "-runs=0"], capture_output=True, text=True, check=False)
    return run_res.returncode == 0


def _compiler_link_inputs(salus_bin: Path) -> list[str]:
    build_dir = salus_bin.parent
    static_lib = build_dir / "libsalus_compiler_lib.a"
    if static_lib.is_file():
        return [str(static_lib)]
    objs = [
        str(p)
        for p in sorted(build_dir.glob("*.o"))
        if p.name != "main.o" and not p.name.startswith(("rt-", "san-rt-"))
    ]
    if not objs:
        raise RuntimeError(f"no compiler archive or object files found under {build_dir}")
    return objs


def _checked_run(cmd: list[str]) -> None:
    res = subprocess.run(cmd, capture_output=True, text=True, check=False)
    if res.returncode != 0:
        raise RuntimeError(f"command failed ({res.returncode}): {' '.join(cmd)}\n{res.stderr}")


def run_suite(
    suite: str,
    *,
    salus_bin: Path | None = None,
    seed: int = DEFAULT_SEED,
    runs: int = DEFAULT_RUNS,
    max_total_time: int = DEFAULT_MAX_TIME_SEC,
    root: Path = ROOT,
) -> dict[str, Any]:
    if suite not in SUITE_TARGETS:
        raise ValueError(f"unknown fuzz suite '{suite}'")
    if runs <= 0:
        raise ValueError(f"runs must be > 0, got {runs}")

    resolved_salus = (salus_bin or Path(os.environ.get("SALUS_BIN") or DEFAULT_SALUS)).resolve()
    if not (resolved_salus.is_file() and os.access(resolved_salus, os.X_OK)):
        raise RuntimeError(f"salus binary missing or not executable: {resolved_salus}")

    cc = _find_tool((os.environ.get("CC"), os.environ.get("SALUS_CC"), "clang", "cc", "gcc"))
    cxx = _find_tool((os.environ.get("SALUS_CLANGXX"), os.environ.get("CXX"), "clang++", "c++", "g++"))
    if not cc or not cxx:
        raise RuntimeError(f"C/C++ compiler not found (cc={cc}, cxx={cxx})")

    compiler_inputs = _compiler_link_inputs(resolved_salus)
    ossl_flags = _find_openssl_flags()

    t_suite_start = time.monotonic()
    target_reports: list[dict[str, Any]] = []
    failures = 0
    errors = 0

    with tempfile.TemporaryDirectory(prefix=f"salus-product-fuzz-{suite}-") as tmp:
        workdir = Path(tmp)
        has_libfuzzer = _probe_cxx_flag(cxx, ["-fsanitize=fuzzer"], workdir)
        has_c99_libfuzzer_asan = has_libfuzzer and _probe_cxx_flag(
            cxx, ["-fsanitize=fuzzer,address,undefined"], workdir
        )
        has_standalone_asan = _probe_cxx_flag(cxx, ["-fsanitize=address,undefined"], workdir)

        fuzz_engine = "libfuzzer" if has_libfuzzer else "standalone_driver"
        driver_obj: Path | None = None
        if not has_libfuzzer:
            driver_src = workdir / "standalone_fuzz_driver.cc"
            driver_src.write_text("#include <algorithm>\n" + STANDALONE_DRIVER_CPP, encoding="utf-8")
            driver_obj = workdir / "standalone_fuzz_driver.o"
            subprocess.run(
                [cxx, "-std=c++20", "-O1", "-c", str(driver_src), "-o", str(driver_obj)],
                check=True,
                capture_output=True,
                text=True,
            )

        base_env = {k: v for k, v in os.environ.items() if k != "LLVM_PROFILE_FILE"}
        base_env["SALUS_STDLIB_DIR"] = str((root / "stdlib").resolve())
        base_env["SALUS_DRIVER_BIN"] = str(resolved_salus)
        base_env["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1"
        base_env["UBSAN_OPTIONS"] = "print_stacktrace=1:halt_on_error=1"

        for spec in SUITE_TARGETS[suite]:
            src_path = (root / spec.source).resolve()
            corpus_src = (root / spec.corpus_dir).resolve()
            if not src_path.is_file():
                raise RuntimeError(f"missing fuzzer source: {src_path}")
            if not corpus_src.is_dir():
                raise RuntimeError(f"missing corpus directory: {corpus_src}")
            corpus_files = sum(1 for p in corpus_src.iterdir() if p.is_file())
            if corpus_files <= 0:
                raise RuntimeError(f"empty corpus directory: {corpus_src}")

            # Always copy corpus to a temporary directory so libFuzzer cannot mutate tracked seeds.
            corpus_tmp = workdir / f"corpus_{spec.name}"
            shutil.copytree(corpus_src, corpus_tmp)

            bin_path = workdir / f"fuzz_{spec.name}"
            t_target_start = time.monotonic()

            if spec.kind == "c99_shim":
                if spec.shim_source is None:
                    raise RuntimeError(f"c99_shim target '{spec.name}' missing shim_source")
                shim_path = (root / spec.shim_source).resolve()
                inc_flags = [f"-I{root / 'runtime/abi'}", *(f"-I{root / p}" for p in spec.extra_includes)]
                link_libs = ["-lpthread"]
                c_extra_flags = list(spec.extra_cflags)
                if spec.needs_openssl:
                    if ossl_flags is None:
                        raise RuntimeError(f"OpenSSL 3 development headers required for target '{spec.name}'")
                    inc_flags.extend(ossl_flags[0])
                    link_libs = [*ossl_flags[1], "-lpthread"]

                if has_libfuzzer:
                    if has_c99_libfuzzer_asan:
                        san_label = "libfuzzer+asan+ubsan"
                        c_san = ["-fsanitize=fuzzer-no-link,address,undefined", "-fno-omit-frame-pointer"]
                        cxx_san = ["-fsanitize=fuzzer,address,undefined", "-fno-omit-frame-pointer"]
                    else:
                        san_label = "libfuzzer"
                        c_san = ["-fsanitize=fuzzer-no-link"]
                        cxx_san = ["-fsanitize=fuzzer"]
                    shim_obj = workdir / f"{spec.name}_shim.o"
                    _checked_run(
                        [cc, "-std=c99", "-O1", "-g", *c_san, *inc_flags, *c_extra_flags, "-c", str(shim_path), "-o", str(shim_obj)]
                    )
                    _checked_run(
                        [cxx, "-std=c++20", "-O1", "-g", *cxx_san, *inc_flags, str(src_path), str(shim_obj), *link_libs, "-o", str(bin_path)]
                    )
                else:
                    if has_standalone_asan:
                        san_label = "asan+ubsan"
                        san_flags = ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
                    else:
                        san_label = "none"
                        san_flags = []
                    shim_obj = workdir / f"{spec.name}_shim.o"
                    drv_obj_san = workdir / f"{spec.name}_driver.o"
                    drv_src_san = workdir / "standalone_fuzz_driver.cc"
                    _checked_run(
                        [cc, "-std=c99", "-O1", "-g", *san_flags, *inc_flags, *c_extra_flags, "-c", str(shim_path), "-o", str(shim_obj)]
                    )
                    _checked_run(
                        [cxx, "-std=c++20", "-O1", "-g", *san_flags, "-c", str(drv_src_san), "-o", str(drv_obj_san)]
                    )
                    _checked_run(
                        [cxx, "-std=c++20", "-O1", "-g", *san_flags, *inc_flags, str(src_path), str(drv_obj_san), str(shim_obj), *link_libs, "-o", str(bin_path)]
                    )
            elif spec.kind == "sal_mir":
                # Never mix -fsanitize=address with uninstrumented compiler/prototype/build/*.o.
                inc_flags = [
                    f"-I{root / 'compiler/prototype'}",
                    *(f"-I{root / 'compiler/prototype' / layer}" for layer in ("frontend", "typeck", "mir", "codegen", "runtime", "cli")),
                    f"-I{root / 'tests/fuzz/sal'}",
                ]
                if has_libfuzzer:
                    san_label = "libfuzzer"
                    _checked_run(
                        [cxx, "-std=c++20", "-O1", "-fsanitize=fuzzer", *inc_flags, str(src_path), *compiler_inputs, "-ldl", "-lpthread", "-o", str(bin_path)]
                    )
                else:
                    assert driver_obj is not None
                    san_label = "none"
                    _checked_run(
                        [cxx, "-std=c++20", "-O1", *inc_flags, str(src_path), str(driver_obj), *compiler_inputs, "-ldl", "-lpthread", "-o", str(bin_path)]
                    )
            else:
                raise ValueError(f"unsupported target kind '{spec.kind}'")

            if has_libfuzzer:
                cmd = [
                    str(bin_path),
                    str(corpus_tmp),
                    f"-seed={seed}",
                    f"-runs={runs}",
                    f"-max_total_time={max_total_time}",
                ]
            else:
                cmd = [str(bin_path), str(corpus_tmp), str(runs), str(seed)]

            run_res = subprocess.run(
                cmd,
                cwd=root,
                env=base_env,
                capture_output=True,
                text=True,
                timeout=max_total_time + 120,
                check=False,
            )
            elapsed_target_ms = round((time.monotonic() - t_target_start) * 1000.0, 2)
            crashes = 0 if run_res.returncode == 0 else 1
            if run_res.returncode != 0:
                failures += 1

            row: dict[str, Any] = {
                "name": spec.name,
                "kind": spec.kind,
                "source": spec.source,
                "source_sha256": _sha256_file(src_path),
                "corpus_dir": spec.corpus_dir,
                "corpus_files": corpus_files,
                "runs": runs,
                "exit_code": run_res.returncode,
                "crashes": crashes,
                "elapsed_ms": elapsed_target_ms,
                "sanitizers": san_label,
            }
            if spec.shim_source is not None:
                row["shim_source"] = spec.shim_source
                row["shim_sha256"] = _sha256_file((root / spec.shim_source).resolve())
            if run_res.returncode != 0:
                row["stderr_tail"] = (run_res.stderr or "")[-500:]
            target_reports.append(row)

    try:
        binary_path_str = resolved_salus.relative_to(root).as_posix()
    except ValueError:
        binary_path_str = str(resolved_salus)

    return {
        "schema": SCHEMA_VERSION,
        "suite": suite,
        "fuzz_engine": fuzz_engine,
        "seed": seed,
        "runs_per_target": runs,
        "product_binary": {
            "path": binary_path_str,
            "sha256": _sha256_file(resolved_salus),
        },
        "elapsed_ms": round((time.monotonic() - t_suite_start) * 1000.0, 2),
        "targets_run": len(target_reports),
        "failures": failures,
        "errors": errors,
        "targets": target_reports,
    }


def validate_product_fuzz_evidence(
    payload: Any,
    *,
    suite: str,
    expected_salus_sha256: str | None = None,
) -> None:
    if not isinstance(payload, dict):
        raise ValueError("product fuzz evidence must be a JSON object")
    raw_text = json.dumps(payload, sort_keys=True)
    for retired in RETIRED_PYTHON_MODELS:
        if retired in raw_text:
            raise ValueError(f"product fuzz evidence references retired Python model '{retired}'")
    if "tls_soup" in payload:
        raise ValueError("legacy Python model field 'tls_soup' must not appear in product fuzz evidence")

    if payload.get("schema") != SCHEMA_VERSION:
        raise ValueError(f"unexpected product fuzz schema: {payload.get('schema')!r}")
    if payload.get("suite") != suite:
        raise ValueError(f"unexpected fuzz suite: {payload.get('suite')!r} (expected {suite!r})")
    if payload.get("fuzz_engine") not in ("libfuzzer", "standalone_driver"):
        raise ValueError(f"unexpected fuzz_engine: {payload.get('fuzz_engine')!r}")
    if type(payload.get("seed")) is not int:
        raise ValueError("fuzz evidence 'seed' must be an int")
    if type(payload.get("runs_per_target")) is not int or payload["runs_per_target"] <= 0:
        raise ValueError("fuzz evidence 'runs_per_target' must be > 0")
    if payload.get("failures") != 0 or payload.get("errors") != 0:
        raise ValueError(f"fuzz evidence reported non-zero failures/errors: {payload.get('failures')}/{payload.get('errors')}")

    pbin = payload.get("product_binary")
    if not isinstance(pbin, dict) or not pbin.get("path"):
        raise ValueError("missing product_binary metadata")
    sha = pbin.get("sha256")
    if not isinstance(sha, str) or not SHA256_RE.fullmatch(sha):
        raise ValueError(f"invalid product_binary.sha256: {sha!r}")
    if expected_salus_sha256 is not None and sha != expected_salus_sha256:
        raise ValueError(f"product_binary.sha256 {sha} does not match manifest salus {expected_salus_sha256}")

    expected_specs = {spec.name: spec for spec in SUITE_TARGETS[suite]}
    targets = payload.get("targets")
    if not isinstance(targets, list):
        raise ValueError("fuzz evidence 'targets' must be a list")
    if payload.get("targets_run") != len(targets):
        raise ValueError("targets_run mismatch")

    seen: dict[str, dict[str, Any]] = {}
    for row in targets:
        if not isinstance(row, dict):
            raise ValueError("target entry must be a dict")
        name = row.get("name")
        if not isinstance(name, str) or name in seen:
            raise ValueError(f"invalid or duplicate fuzz target entry: {name!r}")
        seen[name] = row

    if set(seen) != set(expected_specs):
        raise ValueError(f"target set mismatch: got {sorted(seen)}, expected {sorted(expected_specs)}")

    for name, spec in expected_specs.items():
        row = seen[name]
        if row.get("source") != spec.source:
            raise ValueError(f"target {name} source mismatch: {row.get('source')!r}")
        if row.get("corpus_dir") != spec.corpus_dir:
            raise ValueError(f"target {name} corpus_dir mismatch: {row.get('corpus_dir')!r}")
        src_sha = row.get("source_sha256")
        if not isinstance(src_sha, str) or not SHA256_RE.fullmatch(src_sha):
            raise ValueError(f"target {name} invalid source_sha256")
        if type(row.get("corpus_files")) is not int or row["corpus_files"] <= 0:
            raise ValueError(f"target {name} corpus_files must be > 0")
        if type(row.get("runs")) is not int or row["runs"] <= 0:
            raise ValueError(f"target {name} runs must be > 0")
        if row.get("exit_code") != 0 or row.get("crashes") != 0:
            raise ValueError(f"target {name} did not succeed cleanly")


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--suite", choices=sorted(SUITE_TARGETS), help="Run product fuzz suite and print/save JSON")
    parser.add_argument("--salus", type=Path, help="Path to salus compiler binary")
    parser.add_argument("--seed", type=int, default=DEFAULT_SEED)
    parser.add_argument("--runs", type=int, default=DEFAULT_RUNS)
    parser.add_argument("--report-json", type=Path, help="Write JSON report to file")
    parser.add_argument("--validate", nargs=2, metavar=("SUITE", "JSON_PATH"), help="Validate a fuzz JSON file")
    args = parser.parse_args(argv)

    if args.validate is not None:
        v_suite, json_path_str = args.validate
        if v_suite not in SUITE_TARGETS:
            print(f"error: unknown suite '{v_suite}'", file=sys.stderr)
            return 2
        payload = json.loads(Path(json_path_str).read_text(encoding="utf-8"))
        expected_sha = _sha256_file(args.salus.resolve()) if args.salus is not None else None
        validate_product_fuzz_evidence(payload, suite=v_suite, expected_salus_sha256=expected_sha)
        print(f"OK: validated {v_suite} product fuzz evidence ({len(payload['targets'])} targets)")
        return 0

    if not args.suite:
        parser.error("either --suite or --validate is required")

    report = run_suite(args.suite, salus_bin=args.salus, seed=args.seed, runs=args.runs)
    text = json.dumps(report, indent=2, sort_keys=True) + "\n"
    if args.report_json is not None:
        args.report_json.parent.mkdir(parents=True, exist_ok=True)
        args.report_json.write_text(text, encoding="utf-8")
    else:
        sys.stdout.write(text)
    return 0 if report["failures"] == 0 and report["errors"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
