#!/usr/bin/env python3
"""Salus 프로토타입을 빌드하고 공개 CLI를 검토 예시에 대해 검증한다."""
import argparse
from contextlib import closing
from datetime import date
import json
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from typing import NamedTuple, Optional, Tuple

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools/doccheck"))
import design_examples
import hazards
import scan

REVIEWED_COMMIT = "3ed62fa20107e3dda9dbbc94f19318c78c005592"
REVIEW_RECORD = f"review/prototype-pilot/technical-review-{REVIEWED_COMMIT[:7]}.json"
PROTO_REL = "compiler/prototype"
PROTO = ROOT / PROTO_REL
PROBE_TIMEOUT = 12
NATIVE_BUILD_TIMEOUT = 60
BUILD_TIMEOUT = 1200
SUITE_TIMEOUT = 1800
LOG_TAIL = 4000
REDACTED = "[REDACTED]"
SANITIZER_FLAGS = ("CXXFLAGS=-O1 -g -fno-omit-frame-pointer "
                   "-fsanitize=address,undefined -fno-sanitize-recover=all")
RUST_GUIDANCE = "Rust 비교 시험을 실행하려면 cargo와 rustc를 PATH에 추가하세요."
DIAGNOSTICS_SUITE = "tests/prototype/test_diagnostics_catalog.py"
FRONTEND_UNIT_SUITE = "tests/unit/test_frontend.py"
# 네이티브 프로그램을 링크하거나 Clang으로 헤더·런타임을 검사하는 단계다. 복수 도구와 독립 회귀는 아래에 둔다.
CLANG_STAGES = (
    "lint", "cli", "diagnostics", "cli-contract", "examples", "examples-e2e", "frontend-unit", "guide-examples", "compiler-examples",
    "m1", "m1-hu-two-paths", "g2-engines", "g2-parity", "claims", "perf-guarantees", "supervisor-dev",
    "compiler-audit-allow", "phi-generic", "editor-formatter-contract", "coding-parse", "cli-sbom-provenance",
    "cli-evidence-coverage", "gateway-product-claims", "scoped-async-borrow", "cli-cross-target", "semantic-units", "release-security",
    "mir-verify", "ast-freeze",
    "native-runtime", "native-lifecycle-asan", "m2-ack-measure", "sbom-sealed-integrity", "m5-evidence", "cvd-drill",
    "qualification-kit", "g4-review-dossier",
    "dicom-echo", "dicom-store", "dicom-query-retrieve",
    "dicom-mwl-acceptance", "dicom-stgcmt-acceptance", "fhir-ig-acceptance", "volume-3d-acceptance",
    "dicom-mpps-acceptance", "fhirpath-subset-acceptance", "fhir-r5-compat-acceptance",
    "process-env-time-io", "filesystem-io", "ergonomics-text-dx", "map-and-json", "native-extern-c",
    "general-net-and-stdlib", "sqlite-and-gateway-live", "rt-pool-abi", "rt-exec-abi", "rt-tls-http-abi", "rt-framing-abi",
    "rt-db-crash-recovery", "rt-observability-abi", "rt-pacs-bridge-abi", "kcenon-live-link", "build-autolink",
    "i64-arithmetic", "pkg-lock-imports", "u32-and-bitwise", "stage7-primitives", "stage7-slices", "stage7-phi-ownership", "phase2c-box-vec-ptr-json", "phase3-secret-phi-dogfooding", "phase4-tcb-coverage", "stdlib-codec-datetime", "stdlib-crypto-and-doc",
    "stdlib-path-cli", "cli-modules-fmt", "cli-repl", "cli-repl-native", "cli-debug-reload",
    "cli-record-interrupted", "cli-lang-core", "cli-record-revision", "cli-record-resume",
    "sync-collections", "acceptance", "claims-harness", "sanitizer-build", "sanitizer-cli", "sanitizer-diagnostics",
    "sanitizer-frontend", "sanitizer-engines", "ai-authoring",
)
CLANG_GUIDANCE = "네이티브 비교에는 clang++가 필요합니다. SALUS_CLANGXX로 경로를 지정할 수 있습니다."
NODE_GUIDANCE = "VS Code 확장 검증에 필요한 Node.js 22 이상을 PATH에 추가하세요."
TOOL_GUIDANCE = {"clang++": CLANG_GUIDANCE, "cargo": RUST_GUIDANCE, "rustc": RUST_GUIDANCE, "node": NODE_GUIDANCE}
# 단계마다 실행 전에 PATH에서 확인하는 외부 도구다(make·Python·C++ 컴파일러는 첫 build 단계가 이미 요구한다). rust 뒤의
# M2 단계는 rustc로 Rust 비교 처리기를 직접 빌드하고, comparison·pilot은 cargo로 비교 크레이트를 직접 빌드한다(rust
# 단계의 산출물을 읽지 않는다). m2-salus·m2-network·m2-restart는 네이티브 처리기도 만든다. 도구가 없으면 그 단계는
# 오류(종료 코드 2)로 멈춘다. `--allow-missing-tool 도구=사유`로 없음을 선언한 도구만 그 단계를 "빠짐"으로 남긴다.
STAGE_TOOLS = {
    **{sid: ("clang++",) for sid in CLANG_STAGES},
    "rust": ("cargo", "rustc"),
    "m2-live": ("rustc",), "m2-salus": ("rustc", "clang++"), "m2-network": ("rustc", "clang++"),
    "m2-restart": ("rustc", "clang++"),
    "comparison": ("cargo", "rustc"), "pilot": ("cargo", "rustc"),
    "editor-lint": ("node",), "debug-adapter": ("node",), "test-explorer": ("node", "clang++"), "editor-modules": ("node",),
}
# 두 빌드 디렉터리는 런타임을 공유하지 않는다. 앞 단계가 빠지면 이 단계도 "빠짐(선행 단계 없음)"이다.
STAGE_PREREQUISITES = {
    "native-lifecycle-asan": ("native-runtime",),
    "array-assign-and-float-range": ("native-runtime",),
    "generic-destructor-debug-repl": ("native-runtime",),
    "stage7-slices": ("native-runtime",),
    "stage7-phi-ownership": ("native-runtime",),
    "phase2c-box-vec-ptr-json": ("native-runtime",),
    "phase3-secret-phi-dogfooding": ("native-runtime",),
    "pacs-v2-decoder": ("native-runtime",),
    "pacs-v2-client": ("native-runtime",),
    **{sid: ("sanitizer-build",) for sid in
       ("sanitizer-cli", "sanitizer-diagnostics", "sanitizer-frontend", "sanitizer-engines")},
}
# tests/·review/ 아래의 test_*.py 가운데 --full 단계로 돌리지 않는 것과 그 사유다. 나머지는 모두 full_stages()의
# 단계에 있어야 하며, tests/verify/test_suite_registry.py가 새 시험 파일의 등록 누락과 낡은 항목을 잡는다.
UNSTAGED_SUITES = {
    "review/gateway-model/test_gwmodel.py": ("9.14 게이트웨이 검토 기록에 딸린 모델 도구의 회귀다. 처리계 시험이 아니며 "
                                             "`python3 -I -m unittest discover -s review/gateway-model`로 돌리며, 자기 디렉터리를 `-s`로 지정해야 가져오기가 된다."),
    "review/p1a-semantics/test_model.py": ("§8.5 축소 입력 검토 기록의 모델 시험이다. 자기 디렉터리를 "
                                           "`unittest discover -s`로 지정해야 가져오기가 되며 CI 정의에서 따로 실행한다."),
}
# 프런트엔드 단위 시험은 make가 환경 변수에서 읽는 CXXFLAGS를 그 빌드 디렉터리를 만들 때와 같게 받아야 링크된다.
# 새니타이저 빌드는 명령줄로 CXXFLAGS를 주므로 같은 값을 환경 변수로 넘긴다. CXX·LDFLAGS는 두 빌드 모두 호출자의
# 환경을 그대로 물려받으므로 따로 넘기지 않는다.
STAGE_ENV = {"sanitizer-frontend": dict([SANITIZER_FLAGS.split("=", 1)])}

# ---------------------------------------------------------------- 단계 선택(--changed, --fast)
# 단계마다 그 단계가 읽는 저장소 경로다. --changed는 바뀐 경로가 하나라도 걸리는 단계만 돈다. 항목은 세 가지다.
# - 문자열: `/`로 끝나면 그 디렉터리 아래 전부, `*`가 있으면 글롭(`**/`는 0개 이상의 디렉터리, `*`는 `/` 밖의 글자),
#   아니면 그 파일 하나. 이 단계가 그 경로의 내용을 읽는다는 뜻이며, 이 항목에 걸린 경로는 "대응표가 아는 경로"다.
# - Broad(...): 그 아래 일부만 읽거나 이름만 훑는 넓은 항목이다. 걸리면 단계는 돌지만 경로를 "안다"고 치지 않는다.
#   그 경로가 다른 문자열 항목에도 걸리지 않으면 전체를 돈다(넓은 항목이 모르는 경로를 가리지 않게 한다).
# - ALWAYS: 읽는 경로를 정하지 못한 단계다. 늘 돈다.
# 항목은 단계의 시험 파일과 그 파일이 가져오거나 부르는 모듈·스크립트에서 저장소 경로 문자열, 읽기 호출, `#include`,
# 서브프로세스 인자를 찾아 정했다. tests/verify/test_verify.py가 시험 파일의 경로 문자열이 그 단계의 항목에 들어
# 있는지(예외는 사유와 함께 그 시험에 둔다)와 표와 단계 정의의 이름이 맞는지를 확인한다.
# 다음은 단계 선택 없이 전체를 돈다: FULL_RUN_PATHS(검증 도구 자신 — 단계 정의와 이 표가 이 파일에 있다 — 와 빌드
# 정의), 그리고 어느 단계의 문자열 항목에도 걸리지 않는 경로.
class Broad(NamedTuple):
    pattern: str


ALWAYS = "always"
PROCESSOR = "compiler/prototype/"
FULL_RUN_PATHS = ("tools/verify.py", "VERSION", "compiler/prototype/Makefile", "review/prototype-rust/Cargo.toml",
                  "review/prototype-rust/Cargo.lock", "editors/vscode/package.json", "editors/vscode/package-lock.json")
_PROTO_TESTS = "tests/prototype/"
_EXAMPLES = Broad("examples/")
# tools/doccheck/scan.py가 내용을 훑는 문서·예제(README.md, docs/**/*.md, examples/**/*.{md,sal})와 doccheck가 읽는
# 등록부(주장 대장, 진단 목록, 문법).
_DOC_SCAN = ("README.md", "docs/**/*.md", "examples/**/*.md", "examples/**/*.sal")
_DOC_REGISTRIES = ("spec/claims.md", "spec/diagnostics.md", "spec/grammar.ebnf", "spec/korean-terminology.json")
_KO_TERMINOLOGY_SCAN = (
    "README.ko.md",
    "SECURITY.ko.md",
    "docs/images/diagrams/*.ko.svg",
    "editors/vscode/README.ko.md",
    "tools/doccheck/README.ko.md",
)
_PARITY_INPUTS = (
    "AGENTS.md",
    "compiler/prototype/Makefile",
    "compiler/prototype/frontend/units.cpp",
    "runtime/adapters/kcenon_ecosystem.json",
    "docs/images/diagrams/",
    "spec/claims.ko.md",
    "SECURITY.md",
    "editors/vscode/README.md",
    "tools/doccheck/README.md",
    "spec/**/*.md",
    "tests/claims/README.md",
    "tests/claims/README.ko.md",
    "tests/ui/README.md",
    "tests/ui/README.ko.md",
    "runtime/abi/",
    "stdlib/salus/",
)
# 검수 사례와 같은 규칙으로 위해 표를 읽는다(tools/verify.py를 가져오면 tools/doccheck의 hazards·scan 등이 함께 온다).
_VERIFY_IMPORT = ("tools/verify.py", "tools/doccheck/", "spec/p0-hazards.md", "spec/p0-hazards.ko.md", "spec/claims.md")
_CLI = (PROCESSOR, _PROTO_TESTS, _EXAMPLES, "review/g2-coverage/linked/", "review/g2-coverage/sources/")
_DIAGNOSTICS = (PROCESSOR, _PROTO_TESTS, "spec/diagnostics.md", "tests/ui/")
# tests/unit/frontend.cpp가 tests/fuzz/valid_programs.hpp와 cpu_job_pool.hpp(-> runtime/abi/salus_rt_pool.h)를 #include 한다.
_FRONTEND_UNIT = (PROCESSOR, "runtime/abi/", "tests/unit/", "tests/fuzz/")
_ENGINES = (PROCESSOR, "tests/g2/", "review/g2-coverage/", _EXAMPLES, "tests/run/")
_M2 = (PROCESSOR, "tests/m2/", "review/m2-equivalence/")
# debug.test.cjs는 review/g2-coverage/linked의 연결 프로그램을, 시험 도우미 editor.cjs는 review 아래 두 파일을 쓴다.
_EDITOR = (PROCESSOR, "editors/vscode/", _PROTO_TESTS, _EXAMPLES, "review/g2-coverage/linked/",
           "review/ai-authoring/observed/", "review/thread-pool/tile_jobs.sal")


def claim_test_inputs(root):
    """주장의 evidence.json이 `verification_tests`로 적은 tests/claims/ 밖의 경로다. 주장 단계는 그 파일이 있는지와 CI가
    돌리는지만 보고 내용은 읽지 않으므로 Broad다. 형식이 틀린 evidence.json은 claims-evidence가 알리므로 건너뛴다."""
    found = set()
    for path in root.glob("tests/claims/CL-*/evidence.json"):
        try:
            tests = json.loads(path.read_text(encoding="utf-8"))["verification_tests"]
        except (OSError, ValueError, KeyError, TypeError):
            continue
        if isinstance(tests, list):
            found.update(test for test in tests if isinstance(test, str) and not test.startswith("tests/claims/"))
    return tuple(map(Broad, sorted(found)))


_CLAIMS = ("tests/claims/", "spec/claims.md", *claim_test_inputs(ROOT))
# 별도 명령줄 인자 없이 실행하는 회귀 시험이다. 첫 경로가 실행 파일이며 나머지는 단계 선택에 쓰는 입력이다.
REGRESSION_SUITES = {
    "c99-vs-kcenon-parity": ("tests/backends/test_c99_vs_kcenon_parity.py",
        PROCESSOR, "runtime/", "stdlib/", "tools/kcenon_deps.py",
        "review/m1-dicom/corpus/", "tests/prototype/test_rt_tls_http_abi.py",
        "tests/prototype/test_rt_pacs_bridge_abi.py"),
    "differential-parity": ("tests/fuzz/differential/test_differential_parity.py",
        PROCESSOR, "runtime/", "stdlib/", "tests/fuzz/"),
    "independent-oracle": ("tests/fuzz/differential/test_independent_oracle.py",
        PROCESSOR, "runtime/", "stdlib/", "tests/fuzz/"),
    "array-assign-and-float-range": ("tests/prototype/test_array_assign_and_float_range.py", PROCESSOR),
    "boundary-guardrails": (
        "tests/prototype/test_boundary_guardrails.py",
        "tools/check_boundary.py",
        "tools/verify.py",
        ".gitattributes",
        "compiler/",
        "runtime/",
        "stdlib/",
        "tests/prototype/test_cli.py",
        Broad("tests/"),
        Broad("review/"),
    ),
    "build-stamp-schema": ("tests/prototype/test_build_stamp_schema.py", "tools/kcenon_deps.py", "runtime/"),
    "combinators-and-assoc-types": ("tests/prototype/test_combinators_and_assoc_types.py", PROCESSOR),
    "declarative-sal-runner": (
        "tests/prototype/test_declarative_sal_runner.py",
        PROCESSOR,
        "tests/ui/",
        "tests/run/",
        "stdlib/",
    ),
    "generic-destructor-debug-repl": ("tests/prototype/test_generic_destructor_debug_repl.py", PROCESSOR),
    "generic-enums-and-impls": ("tests/prototype/test_generic_enums_and_impls.py", PROCESSOR),
    "integer-unit-convert": ("tests/prototype/test_integer_unit_convert.py", PROCESSOR),
    "lang-core-completeness": ("tests/prototype/test_lang_core_completeness.py", PROCESSOR),
    "lang-ergonomics-and-combinators": ("tests/prototype/test_lang_ergonomics_and_combinators.py", PROCESSOR),
    "mir-precision-mode": ("tests/prototype/test_mir_precision_mode.py", PROCESSOR, "stdlib/"),
    "wave2-claim-subscopes": ("tests/prototype/test_wave2_claim_subscopes.py", PROCESSOR, "stdlib/", "runtime/"),
    "local-and-disjoint-borrows": ("tests/prototype/test_local_and_disjoint_borrows.py", PROCESSOR),
    "multi-param-generics": ("tests/prototype/test_multi_param_generics.py", PROCESSOR),
    "mut-borrow-params": ("tests/prototype/test_mut_borrow_params.py", PROCESSOR),
    "nll-and-cross-feature": ("tests/prototype/test_nll_and_cross_feature.py", PROCESSOR),
    "opus55-compiler-soundness": ("tests/prototype/test_opus55_compiler_soundness.py", PROCESSOR, "stdlib/", "tests/fuzz/"),
    "opus55-runtime-systems": ("tests/prototype/test_opus55_runtime_systems.py", PROCESSOR, "stdlib/", "runtime/"),
    "opus55-stdlib-pure": ("tests/prototype/test_opus55_stdlib_pure.py", PROCESSOR, "stdlib/", "runtime/"),
    "pacs-v2-decoder": (
        "tests/prototype/test_pacs_v2_decoder.py",
        PROCESSOR,
        "stdlib/",
        "tests/run/declarative/",
        "tests/ui/declarative/",
    ),
    "pacs-v2-client": (
        "tests/prototype/test_pacs_v2_client.py",
        PROCESSOR,
        "stdlib/",
        "runtime/abi/",
    ),
    "ref-returns-and-concept-check": ("tests/prototype/test_ref_returns_and_concept_check.py", PROCESSOR),
    "safety-class-and-phi-map": ("tests/prototype/test_safety_class_and_phi_map.py", PROCESSOR),
    "stdlib-core-modules": ("tests/prototype/test_stdlib_core_modules.py", PROCESSOR, "stdlib/", "runtime/"),
    "stdlib-medical-modules": ("tests/prototype/test_stdlib_medical_modules.py", PROCESSOR, "stdlib/", "runtime/", "review/m1-fhir/corpus/", "review/m1-dicom/corpus/"),
    "stdlib-tui": ("tests/prototype/test_stdlib_tui.py", PROCESSOR, "stdlib/"),
    "sync-collections": ("tests/prototype/test_sync_and_collections.py", PROCESSOR, "stdlib/", "runtime/"),
    "three-engine-fuzz": ("tests/prototype/test_three_engine_fuzz.py", PROCESSOR),
    "g3-product-fuzz": (
        "tests/prototype/test_g3_product_fuzz.py",
        PROCESSOR,
        "tools/product_fuzz_evidence.py",
        "stdlib/",
        "runtime/abi/",
        "tests/fuzz/",
    ),
    "g3b-product-fuzz": (
        "tests/prototype/test_g3b_product_fuzz.py",
        PROCESSOR,
        "tools/product_fuzz_evidence.py",
        "stdlib/",
        "runtime/abi/",
        "tests/fuzz/",
    ),
    "validate-ref": ("tests/prototype/test_validate_ref.py", "tools/validate_ref.py"),
}
# 독립 회귀 가운데 이 세 도구 시험을 제외한 단계는 네이티브 프로그램을 링크한다.
STAGE_TOOLS.update({sid: ("clang++",) for sid in REGRESSION_SUITES
                    if sid not in ("boundary-guardrails", "build-stamp-schema", "validate-ref")})
KNOWN_TOOLS = tuple(sorted({tool for tools in STAGE_TOOLS.values() for tool in tools}))
STAGE_INPUTS = {
    "lint": (PROCESSOR, "tools/lint.py"),
    "cli": _CLI,
    "frontend-golden": (PROCESSOR, _PROTO_TESTS),
    "diagnostics": _DIAGNOSTICS,
    "cli-contract": (PROCESSOR, _PROTO_TESTS),
    # examples/ 아래 모든 파일의 목록을 대조하고, README.md의 링크, docs/usage.md의 문구와 줄·바이트 수치, 위해 시험
    # 픽스처(tests/run·tests/ui의 p0-*.sal)를 읽는다.
    "examples": (PROCESSOR, _PROTO_TESTS, _EXAMPLES, "stdlib/", "README.md", "README.ko.md", "docs/usage.md", "docs/usage.ko.md", "tests/run/", "tests/ui/"),
    "examples-e2e": (PROCESSOR, _PROTO_TESTS, _EXAMPLES, "stdlib/", "runtime/", "review/m1-dicom/corpus/", "README.md", "README.ko.md", "docs/usage.md", "docs/usage.ko.md", "tests/run/", "tests/ui/"),
    "frontend-unit": _FRONTEND_UNIT,
    # check.py --syntax는 scan.py로 README.md·docs·examples의 문서와 예제를 훑고 주장 대장·진단 목록·문법·정합성(parity)을 읽는다.
    "doccheck": ("tools/doccheck/", *_DOC_SCAN, *_DOC_REGISTRIES, *_KO_TERMINOLOGY_SCAN, *_PARITY_INPUTS),
    # 대부분은 임시 디렉터리의 가짜 문서로 시험하지만 test_repository_public_inputs가 저장소 자체에 check.py를 돌린다.
    "doc-tests": ("tools/doccheck/", "tests/doc/", *_DOC_SCAN, *_DOC_REGISTRIES, *_KO_TERMINOLOGY_SCAN, *_PARITY_INPUTS),
    "design-syntax": ("tools/doccheck/", "tests/doc/", "spec/grammar.ebnf", "examples/batch_latency.sal"),
    # scan(ROOT)으로 저장소 문서 전체를 훑고 markers.check가 진단 목록을 읽는다.
    "guide-examples": (PROCESSOR, "tools/doccheck/", "tests/doc/", "docs/guide/", *_DOC_SCAN, "spec/diagnostics.md"),
    # examples/의 .salproj를 모두 찾고, tests/doc/prelude의 목록이 가리키는 자료를 읽는다.
    "compiler-examples": (PROCESSOR, "tools/doccheck/", "tests/doc/", *_DOC_SCAN, *_DOC_REGISTRIES,
                          "examples/**/*.salproj", _EXAMPLES),
    "m1": (PROCESSOR, "tests/m1/", "review/m1-units/"),
    "m1-hl7-corpus": ("tests/m1/", "review/m1-hl7/", "review/m2-equivalence/"),
    "m1-hl7-dictionary": ("tests/m1/", "review/m1-hl7/", "review/m2-equivalence/"),
    "m1-fhir-corpus": ("tests/m1/", "review/m1-fhir/", "review/m2-equivalence/"),
    # review/m1-dicom/make_corpus.py가 examples/dicom/ct_fixture.sal을 처리계로 실행한다.
    "m1-dicom-corpus": (PROCESSOR, "tests/m1/", "review/m1-dicom/", "examples/dicom/"),
    "m1-dicom-dictionary": ("tests/m1/", "review/m1-dicom/", "examples/dicom/"),
    "m1-ucum-dictionary": ("tests/m1/", "review/m1-units/"),
    "m1-hu-oracle": ("tests/m1/", "review/m1-hu/"),
    "m1-hu-two-paths": (PROCESSOR, "review/m1-hu/", "tests/m1/test_hu_two_paths.py"),
    "track-m-reproducibility": ("review/m1-seeds.tsv", "review/m1-hl7/", "review/m1-fhir/", "review/m1-dicom/",
                                "review/m1-hu/", "review/m1-units/", "review/m2-equivalence/", "review/m4-gateway/",
                                "docs/prereg/g1-decision-package.md", "docs/prereg/m1-readiness.md",
                                "docs/prereg/m3-mvp-hazards.md", "spec/gateway-transitions.md",
                                "tools/gateway_journal.py", "tools/quarantine_cli.py", "tests/m1/",
                                "tests/m2/test_equivalence.py"),
    # review/m1-seeds.tsv의 행이 세 말뭉치의 원본 파일과 그 해시를 가리킨다.
    "m1-seed-catalog": ("tests/m1/", "review/m1-seeds.tsv", "review/m1-hl7/corpus/", "review/m1-fhir/corpus/",
                        "review/m1-dicom/corpus/"),
    "m2": ("tests/m2/", "review/m2-equivalence/"),
    # MIR 명령 목록(compiler/prototype/mir/mir.hpp)과 사전 등록 문서의 목록을 대조한다.
    "g2-audit": (PROCESSOR, "tests/g2/", "review/g2-coverage/", _EXAMPLES, "docs/prereg/g2-mir-inventory.md"),
    "g2-prototype": (PROCESSOR, "tests/g2/", "review/g2-coverage/", _EXAMPLES),
    "g2-engines": _ENGINES,
    "g2-parity": (PROCESSOR, "tests/g2/", "review/p1a-semantics/"),
    "claims": (PROCESSOR, *_CLAIMS, "spec/grammar.ebnf", "tools/doccheck/claims.py"),
    "claims-evidence": (*_CLAIMS, "spec/claims.ko.md", Broad(".github/workflows/")),
    "perf-guarantees": (PROCESSOR, "tests/perf/", "tools/bench.py", "tests/bench/"),
    "p1b-acceptance": (PROCESSOR, "tests/prototype/test_p1b_acceptance.py"),
    "supervisor-dev": (PROCESSOR, "tests/prototype/test_supervisor_and_dev.py"),
    "compiler-audit-allow": (PROCESSOR, "tests/prototype/test_compiler_audit_and_allow.py"),
    "phi-generic": (PROCESSOR, "tests/prototype/test_phi_generic.py"),
    "cli-lint-safety-class": (
        PROCESSOR,
        "VERSION",
        "Dockerfile",
        "stdlib/",
        "editors/vscode/package.json",
        "tools/qualification_kit.py",
        "tests/prototype/test_cli_lint_and_safety_class.py",
    ),
    "cli-pkg-lock": (PROCESSOR, "tests/prototype/test_cli_pkg_lock.py"),
    "editor-formatter-contract": (PROCESSOR, "tests/prototype/test_editor_formatter_contract.py"),
    "cli-extern-bindgen": (PROCESSOR, "tests/prototype/test_cli_extern_bindgen.py"),
    "coding-parse": (PROCESSOR, "tests/prototype/test_coding_parse.py"),
    "cli-sbom-provenance": (
        PROCESSOR,
        "VERSION",
        "stdlib/",
        "runtime/",
        "tests/prototype/test_cli_sbom_provenance.py",
        "runtime/adapters/kcenon.lock.json",
    ),
    "cli-seal-diagnostics": (
        PROCESSOR,
        "docs/prereg/g4-decision-package.md",
        "spec/soup-inventory.md",
        "spec/soup-inventory.ko.md",
        "tools/sealed_diag_drill.py",
        "tools/drill_audit.py",
        "tests/prototype/test_cli_seal_diagnostics.py",
    ),
    "cli-evidence-coverage": (
        PROCESSOR,
        "runtime/adapters/kcenon.lock.json",
        "stdlib/",
        "tests/prototype/test_cli_evidence_coverage.py",
    ),
    "units-display-entry": (PROCESSOR, "stdlib/salus/clinical/units.sal", "tests/run/p0-units-display-entry.sal", "tests/prototype/test_units_display_entry.py"),
    "release-output-channels": (PROCESSOR, "stdlib/salus/", "tests/prototype/test_release_output_channels.py"),
    "gateway-product-claims": (PROCESSOR, "runtime/", "stdlib/", "review/m4-gateway/", "tests/prototype/test_gateway_product_claims.py"),
    "scoped-async-borrow": (PROCESSOR, "tests/prototype/test_scoped_async_borrow.py"),
    "multiplatform-docker": (
        "Dockerfile",
        ".dockerignore",
        ".github/workflows/docker-multiarch.yml",
        "docs/container.md",
        "LICENSE",
        "NOTICE",
        "TRADEMARKS.md",
        "THIRD-PARTY-NOTICES.txt",
        "tests/prototype/test_multiplatform_docker.py",
    ),
    "devcontainer-contract": (".devcontainer/devcontainer.json", ".vscode/launch.json", ".vscode/tasks.json",
                              ".vscode/extensions.json", ".gitignore", "Dockerfile", "docs/container.md",
                              "tests/prototype/test_devcontainer_contract.py"),
    "cli-cross-target": (
        PROCESSOR,
        "VERSION",
        "LICENSE",
        "NOTICE",
        "TRADEMARKS.md",
        "THIRD-PARTY-NOTICES.txt",
        "stdlib/",
        "runtime/",
        "tools/install-release.sh",
        "tools/vscode-templates/",
        "tools/generate_release_sbom.py",
        ".github/workflows/release-multiplatform.yml",
        "docs/adr/adr-013-posix-v1-platform-policy.md",
        "runtime/adapters/CMakeLists.txt",
        "editors/vscode/",
        "tests/prototype/test_cli_cross_target.py",
    ),
    "semantic-units": (PROCESSOR, "tests/prototype/test_semantic_units.py"),
    "release-security": (PROCESSOR, "tests/prototype/test_release_security.py"),
    "mir-verify": (PROCESSOR, "stdlib/", "tests/run/", _EXAMPLES, "tests/prototype/test_mir_verify.py"),
    "ast-freeze": (
        PROCESSOR,
        "docs/adr/adr-017-execution-engine-consolidation.md",
        "docs/adr/adr-017-execution-engine-consolidation.ko.md",
        "CONTRIBUTING.md",
        "AGENTS.md",
        "tests/ui/declarative/README.md",
        "tests/prototype/test_ast_freeze.py",
    ),
    "native-runtime": (PROCESSOR,),
    "native-lifecycle-asan": (PROCESSOR, "tests/g2/test_native_lifecycle_asan.py"),
    "g2-linux-evidence-contract": ("review/g2-coverage/plan.json", "review/g2-coverage/evidence/e6a359b-linux-x86-64/", "tests/g2/test_g2_evidence_contract.py"),
    "m2-a08-a40": ("tools/m2_adt_a08_a40.py", "tests/prototype/test_m2_a08_a40.py"),
    "m2-ack-measure": _M2,
    "g3-linux-evidence-contract": (
        PROCESSOR,
        "review/m2-equivalence/evidence/",
        "review/m2-equivalence/measure_ack.py",
        "tools/product_fuzz_evidence.py",
        "stdlib/",
        "runtime/abi/",
        "tests/fuzz/",
        "tests/m2/test_g3_evidence_contract.py",
    ),
    "g3b-reconcile-hu": (
        "tools/quarantine_cli.py",
        "tools/g3b_reconcile_walkthrough.py",
        "compiler/prototype/cli/cli_evidence.cpp",
        "docs/safety-manual.md",
        "docs/prereg/g3b-decision-package.md",
        "docs/prereg/g3b-med-ops-formative.md",
        "review/m1-hu/",
        "tests/prototype/test_g3b_reconcile_and_hu.py",
    ),
    "m4-gateway-differential": ("review/m4-gateway/", "tools/gateway_journal.py", "tools/quarantine_cli.py", "tests/prototype/test_m4_gateway_differential.py"),
    "sbom-sealed-integrity": (PROCESSOR, "tests/prototype/test_sbom_sealed_integrity.py"),
    "m5-evidence": (PROCESSOR, "usability/reconciliation-cli-handoff.json",
                    "tests/prototype/test_m5_and_evidence.py"),
    "cvd-drill": (PROCESSOR, "SECURITY.md", "spec/soup-inventory.md", "docs/prereg/g4-decision-package.md",
                  "runtime/adapters/kcenon.lock.json", "stdlib/", "runtime/",
                  "tools/cvd_drill.py", "tools/drill_audit.py",
                  "tests/prototype/test_cvd_drill.py"),
    "qualification-kit": (PROCESSOR, "VERSION", "docs/safety-manual.md", "SECURITY.md",
                          "spec/soup-inventory.md", "runtime/adapters/kcenon.lock.json",
                          "stdlib/", "runtime/",
                          "usability/reconciliation-cli-handoff.json",
                          "tools/qualification_kit.py",
                          "tests/prototype/test_qualification_kit.py"),
    "g4-review-dossier": (PROCESSOR, "VERSION", "SECURITY.md", "docs/safety-manual.md",
                          "spec/soup-inventory.md", "runtime/adapters/kcenon.lock.json",
                          "stdlib/", "runtime/",
                          "usability/reconciliation-cli-handoff.json",
                          "review/g4-llm-proxy/",
                          "docs/prereg/g4-decision-package.md",
                          "docs/prereg/g4-security-medical-review.md",
                          "docs/prereg/g4-security-medical-review.ko.md",
                          "tools/g4_review_dossier.py",
                          "tools/qualification_kit.py",
                          "tools/cvd_drill.py", "tools/sealed_diag_drill.py",
                          "tools/g3b_reconcile_walkthrough.py", "tools/quarantine_cli.py",
                          "tools/drill_audit.py",
                          "examples/hospital_gateway/",
                          "tests/prototype/test_g4_review_dossier.py"),
    "dicom-echo": (PROCESSOR, "examples/dicom/", "tests/dicom/test_echo.py", "tests/dicom/requirements.txt"),
    "dicom-store": (PROCESSOR, "examples/dicom/", "review/m1-dicom/", "tests/dicom/test_echo.py",
                    "tests/dicom/test_store.py", "tests/dicom/requirements.txt"),
    "dicom-query-retrieve": (PROCESSOR, "examples/dicom/", "tests/dicom/test_echo.py", "tests/dicom/test_store.py",
                             "tests/dicom/test_query_retrieve.py", "tests/dicom/captures/",
                             "tests/dicom/requirements.txt"),
    "dicom-mwl-acceptance": (PROCESSOR, "examples/dicom_mwl/", "tests/dicom/test_mwl_acceptance.py", "tests/dicom/requirements.txt"),
    "dicom-stgcmt-acceptance": (PROCESSOR, "examples/dicom_stgcmt/", "stdlib/", "runtime/", "tests/dicom/test_stgcmt_acceptance.py", "tests/dicom/requirements.txt"),
    "fhir-ig-acceptance": (PROCESSOR, "examples/fhir_ig_validator/", "stdlib/", "review/m1-fhir/", "tests/prototype/test_fhir_ig_acceptance.py"),
    "volume-3d-acceptance": (PROCESSOR, "examples/volume_3d_measure/", "tests/prototype/test_volume_3d_acceptance.py"),
    "target-approval-contract": (
        "VERSION",
        "examples/logic.sal",
        "review/g2-coverage/plan.json",
        "review/target-approval/",
        ".github/workflows/linux-arm64-target-approval.yml",
        ".github/workflows/macos-arm64-target-approval.yml",
        "scripts/ci/macos-arm64.yml",
        "scripts/ci/check_macos_pr.py",
        ".github/workflows/ci-matrix.yml",
        ".github/workflows/prototype-regression.yml",
        ".github/workflows/prototype-units.yml",
        ".github/workflows/kcenon-live-link.yml",
        ".github/workflows/release-multiplatform.yml",
        "docs/prereg/v1.1-native-target-approval.md",
        "docs/adr/adr-013-posix-v1-platform-policy.md",
        "tests/g2/test_target_approval_contract.py",
    ),
    "dicom-mpps-acceptance": (PROCESSOR, "examples/dicom_mpps/", "tests/dicom/test_mpps_acceptance.py"),
    "fhirpath-subset-acceptance": (PROCESSOR, "examples/fhirpath_subset/", "tests/prototype/test_fhirpath_acceptance.py"),
    "fhir-r5-compat-acceptance": (PROCESSOR, "examples/fhir_r5_compat/", "stdlib/", "tests/prototype/test_fhir_r5_acceptance.py"),
    "process-env-time-io": (PROCESSOR, "tests/prototype/test_process_env_time_io.py"),
    "filesystem-io": (PROCESSOR, "tests/prototype/test_filesystem_io.py"),
    "ergonomics-text-dx": (PROCESSOR, "tests/prototype/test_ergonomics_text_dx.py"),
    "map-and-json": (PROCESSOR, "tests/prototype/test_map_and_json.py"),
    "native-extern-c": (PROCESSOR, "tests/prototype/test_native_extern_c.py"),
    "general-net-and-stdlib": (PROCESSOR, "stdlib/", "tests/prototype/test_general_net_and_stdlib.py"),
    "sqlite-and-gateway-live": (PROCESSOR, "runtime/", "stdlib/", "tests/prototype/test_sqlite_and_gateway_live.py"),
    "rt-pool-abi": (PROCESSOR, "runtime/", "stdlib/", "tools/kcenon_deps.py", "tests/prototype/test_rt_pool_abi.py"),
    "rt-exec-abi": (PROCESSOR, "runtime/", "tests/prototype/test_rt_exec_abi.py"),
    "rt-tls-http-abi": (PROCESSOR, "runtime/", "stdlib/", "tests/prototype/test_rt_tls_http_abi.py"),
    "rt-framing-abi": (PROCESSOR, "runtime/", "stdlib/", "tests/prototype/test_rt_framing_abi.py"),
    "rt-db-crash-recovery": (PROCESSOR, "runtime/", "stdlib/", "tests/prototype/test_rt_db_crash_recovery.py",
                             "tests/prototype/support/imaging_recovery.sal",
                             "tests/prototype/support/pacs_before_ack.c", "examples/dicom/"),
    "rt-observability-abi": (PROCESSOR, "runtime/", "stdlib/", "tests/prototype/test_rt_observability_abi.py"),
    "rt-pacs-bridge-abi": (PROCESSOR, "runtime/", "stdlib/", "docs/runtime/", "review/m1-dicom/corpus/", "tests/ui/declarative/dicom_typed_tag_reject.sal", "tests/prototype/test_rt_pacs_bridge_abi.py"),
    "kcenon-live-link": (PROCESSOR, "runtime/", "stdlib/", "tools/kcenon_deps.py", "review/m1-dicom/corpus/", "tests/prototype/test_rt_pacs_bridge_abi.py", "tests/prototype/test_kcenon_live_link.py", "tests/prototype/test_pacs_v2_client.py"),
    "build-autolink": (PROCESSOR, "stdlib/", "runtime/", "tools/kcenon_deps.py", "tests/prototype/test_build_autolink.py"),
    "i64-arithmetic": (PROCESSOR, "tests/prototype/test_i64_arithmetic.py"),
    "pkg-lock-imports": (PROCESSOR, "stdlib/salus/", "tests/prototype/test_pkg_lock_imports.py"),
    "cli-lsp": (PROCESSOR, "tests/prototype/test_cli_lsp.py"),
    "u32-and-bitwise": (PROCESSOR, "tests/prototype/test_u32_and_bitwise.py"),
    "stage7-primitives": (PROCESSOR, "tests/prototype/test_stage7_primitives.py"),
    "stage7-slices": (PROCESSOR, "tests/prototype/test_stage7_slices.py"),
    "stage7-phi-ownership": (PROCESSOR, "tests/prototype/test_stage7_phi_ownership.py"),
    "phase2c-box-vec-ptr-json": (PROCESSOR, "stdlib/", "tests/prototype/test_phase2c_box_vec_ptr_json.py"),
    "phase3-secret-phi-dogfooding": (PROCESSOR, "stdlib/", "runtime/abi/", "tests/prototype/test_phase3_secret_phi_dogfooding.py"),
    "phase4-tcb-coverage": (PROCESSOR, "stdlib/", "runtime/abi/", "tests/prototype/test_phase4_tcb_coverage.py"),
    "stdlib-codec-datetime": (PROCESSOR, "stdlib/", "tests/prototype/test_stdlib_codec_datetime_worker.py"),
    "stdlib-crypto-and-doc": (
        PROCESSOR,
        "tests/prototype/test_stdlib_crypto_and_doc.py",
        "stdlib/salus/",
        "runtime/abi/",
    ),
    "stdlib-path-cli": (PROCESSOR, "tests/prototype/test_stdlib_path_cli.py", "stdlib/salus/"),
    "cli-modules-fmt": _CLI,
    "cli-repl": _CLI,
    "cli-repl-native": _CLI,
    "cli-debug-reload": _CLI,
    "cli-record-interrupted": _CLI,
    "cli-lang-core": _CLI,
    "cli-record-revision": _CLI,
    "cli-record-resume": _CLI,
    **REGRESSION_SUITES,
    "acceptance": (PROCESSOR, "stdlib/", "tests/acceptance/", "tools/acceptance.py", *_VERIFY_IMPORT),
    "claims-harness": (PROCESSOR, *_CLAIMS, "spec/grammar.ebnf", "tools/doccheck/claims.py"),
    # review/g1-comparison/prepare.py는 review/prototype-pilot의 사례·벤치(처리계와 Rust 비교 크레이트를 빌드한다)와
    # review/g1-ownership의 후보를 읽고 compiler/prototype의 Git 상태를 기록한다.
    "g1-comparison": (PROCESSOR, _PROTO_TESTS, "review/g1-comparison/", "review/g1-ownership/",
                      "review/prototype-pilot/", "review/prototype-rust/"),
    # tests/·review/ 아래 test_*.py의 이름을 훑는다(내용은 읽지 않는다). tools/ 전체를 복사해 verify.py를 가져온다.
    "suite-registry": (Broad("tests/"), Broad("review/"), "tools/verify.py", "tools/doccheck/"),
    # 도구 시험 세 개는 가짜 처리계로 돌지만 읽는 경로를 다 확인하지 못했다. 싼 단계라 늘 돈다.
    "coverage-tool": ALWAYS,
    "mutate-tool": ALWAYS,
    "acceptance-tool": ("tests/verify/", "tools/acceptance.py", *_VERIFY_IMPORT, "tests/acceptance/"),
    "quality-tool": ALWAYS,
    "sanitizer-build": (PROCESSOR,),
    "sanitizer-cli": _CLI,
    "sanitizer-diagnostics": _DIAGNOSTICS,
    "sanitizer-frontend": _FRONTEND_UNIT,
    "sanitizer-engines": _ENGINES,
    "rust": ("review/prototype-rust/",),
    "m2-live": _M2,
    "m2-salus": _M2,
    "m2-network": _M2,
    "m2-restart": _M2,
    "comparison": (PROCESSOR, _PROTO_TESTS, "examples/prototype.sal", "review/prototype-rust/"),
    # review/prototype-pilot/bench.py가 처리계와 Rust 비교 크레이트를 직접 빌드한다.
    "pilot": (PROCESSOR, _PROTO_TESTS, "review/prototype-pilot/", "review/prototype-rust/"),
    "ai-authoring": (PROCESSOR, _PROTO_TESTS, "review/ai-authoring/", "review/prototype-pilot/", "review/prototype-rust/",
                     "tools/doccheck/", "spec/grammar.ebnf"),
    "editor-lint": _EDITOR,
    "debug-adapter": _EDITOR,
    "test-explorer": _EDITOR,
    "editor-modules": _EDITOR,
    # 격리된 체크아웃에 tools/verify.py, tools/doccheck, spec/의 세 문서, tests/ui·tests/run, 검수 사례의 소스를 복사해
    # 실제 처리계로 실행하고, tools/lint.py를 시험한다. StageInputsCoverReads가 모든 단계의 시험 파일과 그것이 가져오거나
    # 부르는 모듈을 훑으므로(다른 단계의 시험 파일에 새 경로를 더하면 이 단계가 실패해야 한다) 그 파일들이 있는 곳을
    # 넓은 항목으로 둔다.
    "verify-tests": (PROCESSOR, "tests/verify/", *_VERIFY_IMPORT, "tools/lint.py", "spec/grammar.ebnf", "tests/ui/",
                     "tests/run/", _EXAMPLES, "tests/prototype/cases/", "review/g2-coverage/sources/",
                     "review/prototype-pilot/technical-review-3ed62fa.json", Broad("tests/"), Broad("review/"),
                     Broad("editors/vscode/"), Broad("tools/"), Broad("stdlib/"), Broad(".github/workflows/")),
}
# 수정할 때마다 돌리는 빠른 검증(--fast)의 단계다. 기본 검수(빌드와 검수 사례)에 더해 린트와, 2026-11-30 같은 기계의
# 실측에서 한 단계가 약 20초 안에 끝난 처리계·문서·도구 시험을 넣었다(합계 약 1분 반. docs/prereg/toolchain-quality.md의
# "단계별 소요 시간과 단계 선택"). 50초를 넘는 단계(cli, examples, m1, acceptance, claims-harness, 새니타이저 등)는 뺐다.
FAST_STAGES = ("lint", "frontend-golden", "diagnostics", "cli-contract", "frontend-unit", "doccheck", "doc-tests",
               "design-syntax", "m1-hl7-corpus", "m1-hl7-dictionary", "m1-fhir-corpus", "m1-dicom-corpus",
               "m1-dicom-dictionary", "m1-ucum-dictionary", "m1-hu-oracle", "m1-hu-two-paths", "track-m-reproducibility", "m1-seed-catalog", "m2", "g2-audit",
               "g2-prototype", "g2-linux-evidence-contract", "claims-evidence", "g1-comparison", "perf-guarantees", "p1b-acceptance", "supervisor-dev", "compiler-audit-allow", "phi-generic", "cli-lint-safety-class", "cli-pkg-lock", "editor-formatter-contract", "cli-extern-bindgen", "coding-parse", "cli-sbom-provenance", "cli-seal-diagnostics", "cli-evidence-coverage", "units-display-entry", "scoped-async-borrow", "multiplatform-docker", "devcontainer-contract", "cli-cross-target", "semantic-units",
               "release-security", "m2-a08-a40",
               "m2-ack-measure", "g3-linux-evidence-contract", "g3b-reconcile-hu", "m4-gateway-differential", "sbom-sealed-integrity", "m5-evidence", "cvd-drill", "qualification-kit", "g4-review-dossier",
               "dicom-mwl-acceptance", "dicom-stgcmt-acceptance", "fhir-ig-acceptance", "volume-3d-acceptance", "target-approval-contract", "dicom-mpps-acceptance", "fhirpath-subset-acceptance", "fhir-r5-compat-acceptance", "process-env-time-io", "filesystem-io", "ergonomics-text-dx", "map-and-json", "native-extern-c", "general-net-and-stdlib", "sqlite-and-gateway-live", "rt-pool-abi", "rt-exec-abi", "rt-tls-http-abi", "rt-framing-abi", "rt-db-crash-recovery", "rt-observability-abi", "rt-pacs-bridge-abi", "kcenon-live-link", "build-autolink", "i64-arithmetic", "pkg-lock-imports", "cli-lsp", "u32-and-bitwise", "stage7-primitives", "stdlib-codec-datetime", "stdlib-crypto-and-doc", "stdlib-tui", "suite-registry", "coverage-tool", "mutate-tool", "acceptance-tool",
               "quality-tool")
CI_PROFILES = {
    "safety-pr": (
        "frontend-golden", "diagnostics", "cli-contract", "examples", "examples-e2e", "frontend-unit",
        "doccheck", "doc-tests", "design-syntax", "guide-examples", "compiler-examples", "m1",
        "m1-hl7-corpus", "m1-hl7-dictionary", "m1-fhir-corpus",
        "m1-dicom-dictionary", "m1-ucum-dictionary", "m1-hu-oracle", "m1-seed-catalog",
        "m2", "g2-audit", "g2-prototype", "claims", "claims-evidence",
        "p1b-acceptance", "supervisor-dev", "compiler-audit-allow", "phi-generic",
        "cli-lint-safety-class", "cli-pkg-lock", "editor-formatter-contract", "cli-extern-bindgen",
        "coding-parse", "cli-sbom-provenance", "cli-seal-diagnostics", "cli-evidence-coverage",
        "units-display-entry", "scoped-async-borrow",
        "multiplatform-docker", "devcontainer-contract", "cli-cross-target", "semantic-units",
        "release-security", "sbom-sealed-integrity", "m5-evidence", "cvd-drill", "native-runtime", "mir-verify", "ast-freeze",
        "qualification-kit",
        "g4-review-dossier",
        "fhir-ig-acceptance",
        "volume-3d-acceptance", "dicom-mpps-acceptance", "fhirpath-subset-acceptance",
        "fhir-r5-compat-acceptance", "process-env-time-io", "filesystem-io",
        "ergonomics-text-dx", "map-and-json", "native-extern-c", "general-net-and-stdlib",
        "release-output-channels",
        "gateway-product-claims",
        "sqlite-and-gateway-live", "rt-pool-abi", "rt-exec-abi", "rt-tls-http-abi", "rt-framing-abi",
        "rt-db-crash-recovery", "rt-observability-abi", "rt-pacs-bridge-abi",
        "build-autolink", "i64-arithmetic", "pkg-lock-imports",
        "cli-lsp", "u32-and-bitwise", "stage7-primitives", "stage7-slices", "stage7-phi-ownership", "phase2c-box-vec-ptr-json", "phase3-secret-phi-dogfooding", "phase4-tcb-coverage", "stdlib-codec-datetime", "stdlib-crypto-and-doc",
        "stdlib-path-cli", "array-assign-and-float-range", "boundary-guardrails",
        "build-stamp-schema", "combinators-and-assoc-types", "declarative-sal-runner",
        "generic-destructor-debug-repl", "generic-enums-and-impls", "integer-unit-convert", "lang-core-completeness",
        "lang-ergonomics-and-combinators", "mir-precision-mode", "wave2-claim-subscopes", "local-and-disjoint-borrows", "multi-param-generics",
        "mut-borrow-params", "nll-and-cross-feature", "opus55-compiler-soundness",
        "opus55-runtime-systems", "opus55-stdlib-pure", "pacs-v2-decoder", "pacs-v2-client", "ref-returns-and-concept-check",
        "safety-class-and-phi-map", "stdlib-core-modules", "stdlib-medical-modules", "stdlib-tui", "sync-collections",
        "three-engine-fuzz", "independent-oracle", "g3-product-fuzz", "g3b-product-fuzz", "validate-ref", "g1-comparison", "suite-registry",
        "coverage-tool", "mutate-tool", "acceptance-tool", "quality-tool", "ai-authoring",
    ),
    "dicom-interop": (
        "m1-dicom-corpus",
        "dicom-echo",
        "dicom-store",
        "dicom-query-retrieve",
        "dicom-mwl-acceptance",
        "dicom-stgcmt-acceptance",
        "dicom-mpps-acceptance",
    ),
    "kcenon-live": (
        "kcenon-live-link",
        "c99-vs-kcenon-parity",
    ),
    "track-m-reference": (
        "m2-a08-a40",
        "g3b-reconcile-hu",
        "m4-gateway-differential",
    ),
    "safety-pr-sanitizers": (
        "native-runtime",
        "native-lifecycle-asan",
        "g2-parity",
        "claims-harness",
        "sanitizer-build",
        "sanitizer-diagnostics",
        "sanitizer-frontend",
        "sanitizer-engines",
    ),
}
SKIP_REASONS = {
    "changed": "바뀐 경로가 이 단계의 입력에 없다",
    "fast": "빠른 검증(--fast)에 넣지 않은 단계다",
    "ci-profile": "CI 프로필(--ci-profile)에 넣지 않은 단계다",
}


def entry_pattern(entry):
    return entry.pattern if isinstance(entry, Broad) else entry


def _glob_regex(pattern):
    out, i = "", 0
    while i < len(pattern):
        if pattern.startswith("**/", i):
            out, i = out + "(?:.*/)?", i + 3
        elif pattern[i] == "*":
            out, i = out + "[^/]*", i + 1
        else:
            out, i = out + re.escape(pattern[i]), i + 1
    return re.compile(out + r"\Z")


def path_matches(path, entry):
    """항목 하나(문자열이나 Broad)가 저장소 기준 경로 path에 걸리는지 본다."""
    pattern = entry_pattern(entry)
    if "*" in pattern:
        return _glob_regex(pattern).match(path) is not None
    return path.startswith(pattern) if pattern.endswith("/") else path == pattern


def selection_table_problems(stage_ids, root=None):
    """STAGE_INPUTS·FAST_STAGES가 단계 정의(stage_ids)와 어긋나는 곳을 문장 목록으로 돌려준다. root를 주면 표의 경로가 그
    체크아웃에 있는지(디렉터리 항목은 디렉터리, 파일 항목은 파일, 글롭은 맞는 파일이 하나 이상)도 본다."""
    problems = [f"단계 대응표에 없는 단계: {sid}" for sid in stage_ids if sid not in STAGE_INPUTS]
    problems += [f"단계 대응표에 없는 단계 이름: {sid}" for sid in STAGE_INPUTS if sid not in stage_ids]
    problems += [f"빠른 검증에 없는 단계 이름: {sid}" for sid in FAST_STAGES if sid not in stage_ids]
    for profile, sids in CI_PROFILES.items():
        problems += [f"CI 프로필 {profile}에 없는 단계 이름: {sid}" for sid in sids if sid not in stage_ids]
        if len(sids) != len(set(sids)):
            problems.append(f"CI 프로필 {profile}에 중복된 단계가 있다")
    for sid, entries in STAGE_INPUTS.items():
        if entries == ALWAYS:
            continue
        if not isinstance(entries, tuple) or not entries:
            problems.append(f"{sid}: 입력이 비어 어떤 변경에도 실행되지 않는다")
            continue
        if root is None:
            continue
        for entry in map(entry_pattern, entries):
            if "*" in entry:
                found = any(path_matches(p.relative_to(root).as_posix(), entry)
                            for p in (root / entry.split("*", 1)[0]).rglob("*") if p.is_file())
            else:
                found = (root / entry).is_dir() if entry.endswith("/") else (root / entry).is_file()
            if not found:
                problems.append(f"{sid}: 없는 경로 {entry}")
    if root is not None:
        problems += [f"전체 실행 경로가 없다: {path}" for path in FULL_RUN_PATHS if not (root / path).is_file()]
    return problems


def select_for_changes(stage_ids, changed):
    """바뀐 경로로 돌릴 단계를 고른다. (돌릴 단계 집합, 전체를 도는 사유 또는 None, 경로별로 걸린 단계).
    전체를 돌 때 집합은 stage_ids 전부다. 바뀐 경로가 없으면 ALWAYS 단계만 돈다."""
    matched = {}
    for path in changed:
        if path in FULL_RUN_PATHS:
            return set(stage_ids), f"검증 도구나 빌드 정의가 바뀌었다: {path}", matched
        hits, known = [], False
        for sid in stage_ids:
            entries = STAGE_INPUTS.get(sid, ALWAYS)
            if entries == ALWAYS:
                continue
            found = [entry for entry in entries if path_matches(path, entry)]
            if found:
                hits.append(sid)
                known = known or any(not isinstance(entry, Broad) for entry in found)
        if not known:
            why = "넓은 항목에만 걸리고 내용을 읽는 단계가 대응표에 없는" if hits else "단계 대응표에 없는"
            return set(stage_ids), f"{why} 경로가 바뀌었다: {path}", matched
        matched[path] = hits
    chosen = {sid for hits in matched.values() for sid in hits}
    chosen |= {sid for sid in stage_ids if STAGE_INPUTS.get(sid, ALWAYS) == ALWAYS}
    # 고른 단계가 산출물을 쓰는 앞 단계도 돈다(sanitizer-* → sanitizer-build).
    chosen |= {prior for sid in chosen for prior in STAGE_PREREQUISITES.get(sid, ())}
    return chosen, None, matched


def skipped_for(chosen):
    """--changed·--fast에서 건너뛸 단계다. 고른 단계가 아니라 대응표에 있는 단계 가운데 고르지 않은 것을 내므로, 표에
    아직 없는 새 단계는 건너뛰지 않고 실행한다."""
    return frozenset(STAGE_INPUTS) - set(chosen)


def git_lines(args):
    """ROOT에서 git을 실행해 NUL로 나뉜 경로 목록을 돌려준다. 실패하면 Infra."""
    rc, out, err = execute(["git", *args], PROBE_TIMEOUT)
    if rc != 0:
        raise Infra(f"git {' '.join(args)} 실패: {(err or out).strip()}")
    return [item for item in out.split("\0") if item]


def changed_paths(base):
    """(기준 이름, 기준 커밋, 바뀐 경로). base...HEAD의 차이, 커밋하지 않은 변경, 추적하지 않는 새 파일을 합친다. 이름을
    바꾼 파일은 옛 경로와 새 경로를 둘 다 낸다(--no-renames)."""
    if not shutil.which("git") or git_head() is None:
        raise Infra("--changed: 이 체크아웃의 Git 정보를 읽을 수 없다(저장소 루트가 Git 작업 트리여야 한다)")
    candidates = [base] if base else ["origin/develop", "develop"]
    for name in candidates:
        rc, commit, _ = execute(["git", "rev-parse", "--verify", "--quiet", name + "^{commit}"], PROBE_TIMEOUT)
        if rc == 0:
            break
    else:
        raise Infra(f"--changed: 기준을 찾을 수 없다({', '.join(candidates)}). --base로 지정한다")
    paths = set(git_lines(["diff", "--name-only", "--no-renames", "-z", f"{name}...HEAD", "--"]))
    paths |= set(git_lines(["diff", "--name-only", "--no-renames", "-z", "HEAD", "--"]))
    paths |= set(git_lines(["ls-files", "--others", "--exclude-standard", "-z"]))
    return name, commit.strip(), sorted(paths)

Diagnostic = Tuple[int, int, str, Optional[str]]  # line, column, code, 선택적 정확한 메시지
Expectation = Tuple[int, str, Optional[Diagnostic]]  # 종료 코드, stdout, 진단


class Trace(NamedTuple):
    pattern: str              # 이 프로브와 관련된 완전한 이벤트 줄을 선택한다.
    events: Tuple[str, ...]   # 중복 횟수를 포함해 순서대로 나열한 예상 줄이다.
    result: Optional[str] = None


RECEIVE_TRACE = r"task=0 await-\S+ op=receive.*"
TIMER_TRACE = r"clock .*|task=\d+ (?:timer|cancel) .*"
ATOMIC_TRACE = r"task=\d+ seqcst-.*"


class Case(NamedTuple):
    id: str
    src: str
    check: Expectation
    run: Expectation
    merge: bool = False
    canary: Optional[str] = None
    fix: Optional[Tuple[str, str]] = None
    effects: Tuple[str, ...] = ()  # 실행 순서대로 기록된 stdout/audit 이벤트다.
    schedule: Optional[str] = None
    trace: Optional[Trace] = None
    input_bytes: Optional[bytes] = None


CASES = (
    Case("fibonacci", "examples/fibonacci.sal",
         check=(0, "", None), run=(0, "fib(10) = 55\nfib(46) = 1836311903\n", None)),
    Case("integer-context", "examples/integers.sal",
         check=(0, "", None), run=(0, "-3\n-3.5\n13\n", None)),
    Case("branch-edges", "examples/branches.sal",
         check=(0, "", None), run=(0, "then\nreturn=1\nelse\nreturn=-1\n", None)),
    Case("short-circuit", "examples/logic.sal",
         check=(0, "", None), run=(0, "false\ntrue\nfalse\n", None)),
    Case("match-queue", "examples/match.sal",
         check=(0, "", None), run=(0, "empty\npaused\nready\n", None)),
    Case("match-gap", "examples/match.sal", fix=('        _ => "waiting",\n', ""),
         check=(1, "", (4, 5, "E_MATCH", "non-exhaustive match: missing 5; add an unguarded arm")),
         run=(1, "", (4, 5, "E_MATCH", "non-exhaustive match: missing 5; add an unguarded arm"))),
    Case("enum-payload", "examples/enum.sal",
         check=(0, "", None), run=(0, "idle\nqueued 3\nretry\nheld 7\n", None)),
    Case("enum-gap", "examples/enum.sal", fix=('        Job::Held { count, .. } => f"held {count}",\n', ""),
         check=(1, "", (10, 5, "E_MATCH", "non-exhaustive match: missing Job::Held; add an unguarded arm")),
         run=(1, "", (10, 5, "E_MATCH", "non-exhaustive match: missing Job::Held; add an unguarded arm"))),
    Case("pattern-bindings", "examples/pattern_bindings.sal",
         check=(0, "", None), run=(0, "idle\nready 2\nempty\nreview\n", None)),
    Case("string-patterns", "examples/string_patterns.sal", check=(0, "", None),
         run=(0, "accepted\nretry\nhold\nunknown\nempty\nskipped\n", None)),
    Case("mutable-batch", "examples/batch_latency.sal", check=(0, "", None),
         run=(0, "total 600 ms, slow 2\n", None)),
    Case("mutable-immutable", "examples/batch_latency.sal", fix=("var slow: i32", "let slow: i32"),
         check=(1, "", (14, 13, "E_TYPE", "cannot assign to immutable binding `slow`; declare it with `var`")),
         run=(1, "", (14, 13, "E_TYPE", "cannot assign to immutable binding `slow`; declare it with `var`"))),
    Case("mutable-unit", "examples/batch_latency.sal", fix=("total += elapsed", "total += 1[kg]"),
         check=(1, "", (12, 15, "E_UNIT", None)), run=(1, "", (12, 15, "E_UNIT", None))),
    Case("while-stream", "examples/loops.sal", input_bytes=b"ACK\r\n\nBUSY\nother\nSTOP\nOK\n",
         check=(0, "", None), run=(0, "accepted\nretry\nunknown\ndone\n", None)),
    Case("while-eof", "examples/loops.sal", input_bytes=b"\r\nOK",
         check=(0, "", None), run=(0, "accepted\ndone\n", None)),
    Case("while-repeated-move", "examples/loops.sal",
         fix=("    while let Record::Line(code) = read_record() {",
              "    let record = read_record();\n    while let Record::Line(code) = record {"),
         check=(1, "", (19, 5, "E_MOVE", "loop may move 'record' more than once")),
         run=(1, "", (19, 5, "E_MOVE", "loop may move 'record' more than once"))),
    Case("string-pattern-gap", "examples/string_patterns.sal", fix=('        _ => "unknown",\n', ""),
         check=(1, "", (11, 5, "E_MATCH", "non-exhaustive match: missing other strings; add an unguarded `_` arm")),
         run=(1, "", (11, 5, "E_MATCH", "non-exhaustive match: missing other strings; add an unguarded `_` arm"))),
    Case("let-else-exit", "examples/pattern_bindings.sal", fix=('return "idle";', '"idle";'),
         check=(1, "", (10, 68, "E_MATCH", "the `else` block of a pattern binding must exit. Add a return or use `if let`")),
         run=(1, "", (10, 68, "E_MATCH", "the `else` block of a pattern binding must exit. Add a return or use `if let`"))),
    Case("precondition", "review/g2-coverage/sources/precondition.sal", merge=True,
         check=(0, "", None), run=(1, "", (4, 5, "E_RUNTIME", "precondition failed in `positive`"))),
    Case("postcondition", "review/g2-coverage/sources/postcondition.sal", merge=True,
         check=(0, "", None), run=(1, "body\n", (4, 5, "E_RUNTIME", "postcondition failed in `positive`"))),
    Case("array-read", "examples/arrays.sal",
         check=(0, "", None), run=(0, "5 mg\n9 mg\n", None)),
    Case("out-of-bounds", "review/g2-coverage/sources/out-of-bounds.sal", merge=True,
         check=(0, "", None), run=(1, "before\n", (5, 11, "E_RUNTIME", "array index out of bounds"))),
    Case("drop-normal", "review/g2-coverage/sources/drop-normal.sal", merge=True,
         check=(0, "", None), run=(0, "body\n", None),
         effects=("stdout:body", "audit:drop-inner", "audit:drop-outer")),
    Case("unwind-assert", "review/g2-coverage/sources/unwind-assert.sal", merge=True,
         check=(0, "", None), run=(1, "body\n", (13, 9, "E_RUNTIME", "assertion failed")),
         effects=("stdout:body", "audit:drop-inner", "audit:drop-outer")),
    Case("panic-cleanup", "tests/run/p0-panic-cleanup.sal", merge=True,
         check=(0, "", None), run=(1, "begin\n", (10, 5, "E_RUNTIME", "assertion failed")),
         effects=("stdout:begin", "audit:worker", "audit:caller")),
    Case("optional-chain", "tests/run/p0-optional-chain.sal", check=(0, "", None), run=(0, "", None)),
    Case("nan-min-max", "tests/run/p0-nan-min-max.sal", check=(0, "", None), run=(0, "", None)),
    Case("explicit-discard", "tests/run/p0-explicit-discard.sal", merge=True, check=(0, "", None),
         run=(0, "result\nfunction argument\nfuture capture\nreceiver\nmethod argument\nclosure argument\ndone\n", None),
         effects=("stdout:result", "audit:sync body", "audit:result", "stdout:function argument", "audit:function argument",
                  "stdout:future capture", "audit:future capture", "stdout:receiver", "stdout:method argument",
                  "audit:method argument", "audit:receiver", "stdout:closure argument", "audit:closure argument", "stdout:done")),
    Case("unused-result", "tests/ui/p0-unused-result.sal",
         check=(1, "", (6, 5, "E_TYPE", "unused Result; handle it or bind it with `let _ =`")),
         run=(1, "", (6, 5, "E_TYPE", "unused Result; handle it or bind it with `let _ =`"))),
    Case("unused-owned-future", "tests/ui/p0-unused-owned-future.sal",
         check=(1, "", (4, 5, "E_TYPE", "unused owned future; await it or bind it with `let _ =`")),
         run=(1, "", (4, 5, "E_TYPE", "unused owned future; await it or bind it with `let _ =`"))),
    Case("unused-async-call", "tests/ui/p0-unused-async-call.sal",
         check=(1, "", (6, 5, "E_TYPE", "`pending` is an async function; await the call directly (`pending(...).await`) "
                                       "or spawn it in a task scope, this call does not produce a storable future")),
         run=(1, "", (6, 5, "E_TYPE", "`pending` is an async function; await the call directly (`pending(...).await`) "
                                     "or spawn it in a task scope, this call does not produce a storable future"))),
    Case("channel-ready", "examples/channel.sal", check=(0, "", None), run=(0, "7\n", None),
         schedule="sender-first", trace=Trace(RECEIVE_TRACE, ("task=0 await-ready op=receive",))),
    Case("channel-suspend", "examples/channel.sal", check=(0, "", None), run=(0, "7\n", None),
         schedule="receiver-first", trace=Trace(RECEIVE_TRACE, ("task=0 await-suspend op=receive",))),
    Case("timeout-cancel", "examples/timeout.sal", check=(0, "", None), run=(0, "timeout\n", None),
         merge=True, effects=("audit:drop-child", "stdout:timeout"), schedule="deadline-first",
         trace=Trace(TIMER_TRACE, ("task=0 timer op=deadline tick=3", "task=1 timer op=sleep tick=5",
                     "clock tick=3", "task=0 cancel tick=3", "task=0 timer op=sleep tick=5", "clock tick=5"))),
    Case("scoped-cpu-jobs", "examples/cpu_jobs.sal", schedule="receiver-first",
         check=(0, "", None), run=(0, "tiles 10, 100, adjusted 115\n", None),
         trace=Trace(r"task=\d+ (?:job-start|collect) .*",
                     ("task=3 job-start priority=High", "task=2 job-start priority=Low",
                      "task=0 collect child=2", "task=0 collect child=3"))),
    Case("windowed-cpu-jobs", "examples/windowed_jobs.sal", input_bytes=b"batch|one\nurgent|AB\n" * 4 + b"normal|final",
         check=(0, "", None), run=(0, "3\n2\n" * 4 + "5\n", None),
         trace=Trace(r"task=0 (?:spawn-job|collect) child=(?:1|8|9)",
                     ("task=0 spawn-job child=1", "task=0 spawn-job child=8", "task=0 collect child=1",
                      "task=0 spawn-job child=9", "task=0 collect child=8", "task=0 collect child=9"))),
    Case("atomic-before", "examples/atomic.sal", check=(0, "", None), run=(0, "", None),
         schedule="store-first", trace=Trace(ATOMIC_TRACE, ("task=1 seqcst-store", "task=2 seqcst-load"), "i32:1")),
    Case("atomic-after", "examples/atomic.sal", check=(0, "", None), run=(0, "", None),
         schedule="load-first", trace=Trace(ATOMIC_TRACE, ("task=2 seqcst-load", "task=1 seqcst-store"), "i32:0")),
    # 시작 소스가 dose/ 아래 다섯 모듈을 가져오고 dose.order의 공개 구조체·열거형을 한정해 쓴다.
    # dose.pump는 자기 파일에서 스코프·CPU 잡·채널·가상 시계·원자 변수를 쓴다. 사본을 만들지 않고 원래 디렉터리를 모듈 뿌리로 쓴다.
    Case("local-modules", "examples/modules/app.sal", check=(0, "", None),
         run=(0, "250 mL over 120 min\n125 mL/h\nwithin the pump limit\n25\naccepted at 125 mL/h\n"
                 "1000 mL/h exceeds 500 mL/h\nnothing to infuse\n17\ntrue\nsegments 125, 1000 mL/h\n"
                 "pressure 40, 90 at tick 4\nhigh pressure 1\ntrue\n", None),
         effects=("audit:sensor 1 stopped", "audit:sensor 4 stopped"), schedule="receiver-first",
         trace=Trace(TIMER_TRACE + r"|task=\d+ (?:job-start|collect) .*",
                     ("task=2 job-start priority=High", "task=1 job-start priority=Low", "task=0 collect child=1",
                      "task=0 collect child=2", "task=0 timer op=deadline tick=5", "task=3 timer op=sleep tick=1",
                      "task=4 timer op=sleep tick=4", "clock tick=1", "clock tick=4"))),
    Case("hl7-required-fields-ack", "tests/run/p0-hl7-required-fields-ack.sal",
         check=(0, "", None), run=(0, "", None)),
    Case("order-version-effects", "tests/run/p0-order-version-effects.sal",
         check=(0, "", None), run=(0, "", None)),
    Case("hl7-lenient-profile", "tests/run/p0-hl7-lenient-profile.sal", merge=True,
         check=(0, "", None), run=(0, "", None),
         effects=("audit:hl7.lenient.warn deviation=missing_msh12",)),
    Case("units-display-entry", "tests/run/p0-units-display-entry.sal",
         check=(0, "", None), run=(0, "", None)),
    Case("net-bounded-timeouts", "tests/run/p0-net-bounded-timeouts.sal",
         check=(0, "", None), run=(0, "", None)),
    Case("idempotent-archive", "tests/run/p0-idempotent-archive.sal",
         check=(0, "", None), run=(0, "", None)),
    Case("audit-fail-closed", "tests/run/p0-audit-fail-closed.sal",
         check=(0, "", None), run=(0, "", None)),
    Case("journal-restart", "tests/run/p0-journal-restart.sal",
         check=(0, "", None), run=(0, "", None)),
    Case("correction-task-lock", "tests/run/p0-correction-task-lock.sal",
         check=(0, "", None), run=(0, "", None)),
    Case("archive-coercion", "tests/run/p0-archive-coercion.sal",
         check=(0, "", None), run=(0, "", None)),
    Case("literal-range", "tests/prototype/cases/i32-range.sal",
         check=(1, "", (3, 22, "E_TYPE", None)), run=(1, "", (3, 22, "E_TYPE", None))),
    Case("div-zero", "review/g2-coverage/sources/div-zero.sal", merge=True,
         check=(0, "", None),
         run=(1, "first\nsecond\n", (4, 18, "E_RUNTIME", "i32 division by zero"))),
    Case("overflow-add", "review/g2-coverage/sources/overflow-add.sal", merge=True,
         check=(0, "", None),
         run=(1, "", (4, 18, "E_RUNTIME", "i32 overflow in `+`"))),
    Case("unit", "tests/prototype/cases/unit.sal",
         check=(1, "", (5, 22, "E_UNIT", None)), run=(1, "", (5, 22, "E_UNIT", None))),
    Case("unit-alias", "tests/run/p0-unit-alias.sal", check=(0, "", None), run=(0, "", None)),
    Case("forbidden-unit", "tests/ui/p0-forbidden-unit.sal",
         check=(1, "", (5, 18, "E_UNIT", "forbidden unit abbreviation 'cc' at character 1 of unit 'cc'; use 'mL' instead")),
         run=(1, "", (5, 18, "E_UNIT", "forbidden unit abbreviation 'cc' at character 1 of unit 'cc'; use 'mL' instead"))),
    Case("range-boundaries", "tests/run/p0-range-boundaries.sal", check=(0, "", None), run=(0, "", None)),
    Case("range-constant", "tests/ui/p0-range-of.sal",
         check=(1, "", (3, 46, "E_TYPE", "constant is outside `BeforeLimit` range 0..350")),
         run=(1, "", (3, 46, "E_TYPE", "constant is outside `BeforeLimit` range 0..350"))),
    Case("f32-range-boundaries", "tests/run/p0-f32-range-boundaries.sal", check=(0, "", None), run=(0, "", None)),
    Case("f32-range-constant", "tests/ui/p0-f32-range-of.sal",
         check=(1, "", (3, 32, "E_TYPE", "constant is outside `SpO2` range 0..=100")),
         run=(1, "", (3, 32, "E_TYPE", "constant is outside `SpO2` range 0..=100"))),
    Case("integer-unit-loss", "tests/ui/p0-integer-unit.sal",
         check=(1, "", (5, 13, "E_UNIT", "cannot convert i32[ms] to i32[s] with `as`: integer unit conversion would divide and could lose a remainder")),
         run=(1, "", (5, 13, "E_UNIT", "cannot convert i32[ms] to i32[s] with `as`: integer unit conversion would divide and could lose a remainder"))),
    Case("frame", "tests/prototype/cases/frame.sal",
         check=(1, "", (5, 33, "E_SPACE", None)), run=(1, "", (5, 33, "E_SPACE", None))),
    Case("phi", "tests/prototype/cases/phi.sal", canary="SYNTHETIC-ID",
         check=(1, "", (4, 26, "E_PHI", None)), run=(1, "", (4, 26, "E_PHI", None))),
    Case("unit-fixed", "tests/prototype/cases/unit.sal",
         fix=("mass + elapsed", "mass / elapsed"),
         check=(0, "", None), run=(0, "250 mg/s\n", None)),
    Case("frame-fixed", "tests/prototype/cases/frame.sal",
         fix=("io::println(origin.distance(other));",
              "let aligned = Affine::<Ras,Lps>::flip_xy() * other;\n"
              "    io::println(origin.distance(aligned));"),
         check=(0, "", None), run=(0, "0 mm\n", None)),
    Case("phi-fixed", "tests/prototype/cases/phi.sal", canary="SYNTHETIC-ID",
         fix=('log::info(f"patient {id}");', 'log::info("accepted");'),
         check=(0, "", None), run=(0, "accepted\n", None)),
)


class Infra(Exception):
    """인프라 문제: 도구/픽스처 없음, 실행 실패, 시간 초과."""


def execute(argv, timeout, merge=False, env=None, stdin_bytes=None):
    try:
        p = subprocess.run(argv, cwd=ROOT,
                           stdin=subprocess.DEVNULL if stdin_bytes is None else None,
                           input=stdin_bytes, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT if merge else subprocess.PIPE,
                           timeout=timeout, env=env)
    except FileNotFoundError:
        raise Infra(f"명령을 찾을 수 없음: {shlex.join(argv)}")
    except subprocess.TimeoutExpired:
        raise Infra(f"{timeout}초 시간 초과: {shlex.join(argv)}")
    except OSError as exc:
        raise Infra(f"실행 실패: {shlex.join(argv)}: {exc}")
    def decode(data):
        return (data or b"").decode("utf-8", "replace").replace("\r\n", "\n")

    return p.returncode, decode(p.stdout), decode(p.stderr)


def git_head():
    """ROOT 자체의 HEAD. Git 저장소가 아니면(상위 저장소 포함) None."""
    if not (ROOT / ".git").exists() or not shutil.which("git"):
        return None
    try:
        rc, top, _ = execute(["git", "rev-parse", "--show-toplevel"], PROBE_TIMEOUT)
        if rc != 0 or Path(top.strip()).resolve() != ROOT:
            return None
        rc, head, _ = execute(["git", "rev-parse", "--verify", "HEAD"], PROBE_TIMEOUT)
    except Infra:
        return None
    return (head.strip() or None) if rc == 0 else None


def recorded_technical_review():
    """보관된 실행에 대한 결정을 현재 테스트 결과와 독립적으로 읽는다."""
    try:
        review = json.loads((ROOT / REVIEW_RECORD).read_text(encoding="utf-8"))["review"]
        summary = {key: review[key] for key in ("status", "scope", "reviewed_commit", "reviewed_on")}
        reviewed_on = date.fromisoformat(summary["reviewed_on"]).isoformat()
    except (OSError, ValueError, KeyError, TypeError, RecursionError):
        return None
    if (summary["status"] != "approved" or summary["scope"] != "prototype_test_results"
            or summary["reviewed_commit"] != REVIEWED_COMMIT or summary["reviewed_on"] != reviewed_on):
        return None
    return {**summary, "record": REVIEW_RECORD}


def block(text, pad="    ", mark="│"):
    """스트림을 읽기 쉬운 여러 줄로 렌더링한다(repr 이스케이프 없음)."""
    if not text:
        return f"{pad}(비어 있음)"
    lines = [f"{pad}{mark} {line}" for line in text.split("\n")]
    if text.endswith("\n"):
        lines.pop()
    else:
        lines.append(f"{pad}(마지막 줄바꿈 없음)")
    return "\n".join(lines)


def header(path, diag):
    line, col, code, _ = diag
    return f"{path}:{line}:{col}: [{code}] "


def stream_ok(text, pre, diag, path):
    if diag is None:
        return text == pre
    if not text.startswith(pre):
        return False
    rest, head, msg = text[len(pre):], header(path, diag), diag[3]
    if msg is not None:
        return rest == head + msg + "\n"
    return (rest.startswith(head) and rest.endswith("\n") and rest.count("\n") == 1
            and rest[len(head):-1].strip() != "")


def expected(pre, diag, path):
    if diag is None:
        return pre
    msg = diag[3] if diag[3] is not None else "<비어 있지 않은 설명 한 줄>"
    return pre + header(path, diag) + msg + "\n"


def verify(label, rc, exp_rc, streams, path):
    probs = [] if rc == exp_rc else [f"{label}: 종료 코드 기대 {exp_rc}, 실제 {rc}"]
    for name, text, pre, diag in streams:
        if not stream_ok(text, pre, diag, path):
            probs.append(f"{label} {name} 불일치\n  기대:\n{block(expected(pre, diag, path))}"
                         f"\n  실제:\n{block(text)}")
    return probs


# 예제 하나의 검사·실행·결합 스트림을 고정 기대값과 각각 대조한다. 한 스트림만 확인하면 출력과 감사의 순서 회귀를 놓칠 수 있다.
# multi_engine=True(--hazard 모드)에서는 MIR 실행기와 네이티브 빌드/실행기까지 3엔진으로 동일하게 대조한다.
def evaluate(case, binary, tmp, multi_engine=False):
    obs, probs, status = [], [], "passed"
    try:
        src = ROOT / case.src
        if not src.is_file():
            raise Infra(f"픽스처 없음: {case.src}")
        arg = case.src  # cwd=ROOT 기준의 argv 표기
        if case.fix:
            old, new = case.fix
            text = src.read_text(encoding="utf-8")
            if text.count(old) != 1:
                raise Infra(f"오래된 수정 패치: {case.src}에서 {old!r}가 정확히 1번이어야 하나 "
                            f"{text.count(old)}번 발견")
            target = tmp / case.id / src.name
            target.parent.mkdir()
            target.write_text(text.replace(old, new), encoding="utf-8")
            arg = str(target)
        audit = "".join(e + "\n" for e in case.effects if e.startswith("audit:"))
        run_options = ["--schedule", case.schedule] if case.schedule else []
        if case.input_bytes is not None:
            fixture = tmp / (case.id + ".input")
            fixture.write_bytes(case.input_bytes)
            run_options.extend(["--input", str(fixture)])
        for phase in ("check", "run"):
            options = run_options if phase == "run" else []
            rc, out, err = execute([str(binary), phase, *options, arg], PROBE_TIMEOUT)
            obs.append({"phase": phase, "returncode": rc, "stdout": out, "stderr": err})
            exp_rc, exp_out, diag = getattr(case, phase)
            probs += verify(phase, rc, exp_rc,
                            [("stdout", out, exp_out, None), ("stderr", err, audit if phase == "run" else "", diag)], arg)
        exp_rc, pre, diag = case.run
        if case.effects:
            pre = "".join(e.removeprefix("stdout:") + "\n" for e in case.effects)
        if case.merge:
            rc, out, _ = execute([str(binary), "run", *run_options, arg], PROBE_TIMEOUT, merge=True)
            obs.append({"phase": "combined", "returncode": rc, "stdout": out, "stderr": ""})
            probs += verify("combined", rc, exp_rc, [("stdout+stderr", out, pre, diag)], arg)
        if case.trace:
            flags = ["--trace-tasks"]
            if case.trace.result is not None:
                flags.append("--trace-result")
            rc, out, trace = execute([str(binary), "run", *run_options, *flags, arg], PROBE_TIMEOUT)
            obs.append({"phase": "task-trace", "schedule": case.schedule,
                        "returncode": rc, "stdout": out, "stderr": trace})
            probs += verify("task-trace", rc, case.run[0], [("stdout", out, case.run[1], None)], arg)
            lines = trace.splitlines()
            events = tuple(line for line in lines if re.fullmatch(case.trace.pattern, line))
            if events != case.trace.events:
                probs.append(f"이벤트 순서 기대 {case.trace.events}, 실제 {events}")
            if case.trace.result is not None:
                observed = [line for line in lines if line.startswith("result ")]
                if observed != ["result " + case.trace.result]:
                    probs.append(f"main 반환값 기대 {case.trace.result}, 실제 {observed}")
        if multi_engine:
            _, run_out, _ = case.run
            rc, out, err = execute([str(binary), "run", "--engine", "mir", *run_options, arg], PROBE_TIMEOUT)
            obs.append({"phase": "mir", "returncode": rc, "stdout": out, "stderr": err})
            probs += verify("mir", rc, exp_rc, [("stdout", out, run_out, None), ("stderr", err, audit, diag)], arg)
            if case.merge:
                mrc, mout, _ = execute([str(binary), "run", "--engine", "mir", *run_options, arg], PROBE_TIMEOUT, merge=True)
                obs.append({"phase": "mir-combined", "returncode": mrc, "stdout": mout, "stderr": ""})
                probs += verify("mir-combined", mrc, exp_rc, [("stdout+stderr", mout, pre, diag)], arg)
            if not case.schedule:
                out_bin = tmp / f"{case.id}.native"
                if case.check[0] != 0:
                    rc, out, err = execute([str(binary), "build", "-o", str(out_bin), arg], NATIVE_BUILD_TIMEOUT)
                    obs.append({"phase": "native", "returncode": rc, "stdout": out, "stderr": err})
                    probs += verify("native", rc, exp_rc,
                                    [("stdout", out, run_out, None), ("stderr", err, audit, diag)], arg)
                    if out_bin.exists():
                        probs.append("native: 거부 사례에서 실행 파일이 생성됨")
                else:
                    if not tool_present("clang++"):
                        raise Infra(CLANG_GUIDANCE)
                    brc, bout, berr = execute([str(binary), "build", "-o", str(out_bin), arg], NATIVE_BUILD_TIMEOUT)
                    if brc != 0 or not out_bin.is_file():
                        obs.append({"phase": "native-build", "returncode": brc, "stdout": bout, "stderr": berr})
                        probs.append(f"native-build: 종료 코드 기대 0, 실제 {brc}\n{block(berr or bout)}")
                    else:
                        rc, out, err = execute([str(out_bin)], PROBE_TIMEOUT, stdin_bytes=case.input_bytes)
                        obs.append({"phase": "native", "returncode": rc, "stdout": out, "stderr": err})
                        probs += verify("native", rc, exp_rc,
                                        [("stdout", out, run_out, None), ("stderr", err, audit, diag)], arg)
                        if case.merge:
                            mrc, mout, _ = execute([str(out_bin)], PROBE_TIMEOUT, merge=True,
                                                   stdin_bytes=case.input_bytes)
                            obs.append({"phase": "native-combined", "returncode": mrc, "stdout": mout, "stderr": ""})
                            probs += verify("native-combined", mrc, exp_rc,
                                            [("stdout+stderr", mout, pre, diag)], arg)
    except (Infra, OSError, UnicodeError) as exc:
        status = "error"
        probs.append(str(exc))
    token = case.canary
    if token and any(token in o["stdout"] or token in o["stderr"] for o in obs):
        probs.append(f"PHI 카나리아 감지: 합성 식별자가 실제 출력에 나타남 ({REDACTED}로 가림)")
    if probs and status == "passed":
        status = "failed"
    result = {"id": case.id, "status": status, "observations": obs}
    if probs:
        result["detail"] = "\n".join(probs)
    if token:  # 모든 비교가 끝난 뒤에만 가린다
        for o in obs:
            o["stdout"] = o["stdout"].replace(token, REDACTED)
            o["stderr"] = o["stderr"].replace(token, REDACTED)
        if "detail" in result:
            result["detail"] = result["detail"].replace(token, REDACTED)
    return result


TEST_SUMMARIES = {
    "unittest": re.compile(r"^Ran (\d+) tests? in [\d.]+s$", re.MULTILINE),
    "cargo": re.compile(r"^test result: ok\. (\d+) passed;", re.MULTILINE),
    "node": re.compile(r"^# pass (\d+)$", re.MULTILINE),
}
# 건너뛴 시험 수다. unittest는 마지막 줄의 `OK (skipped=N)`·`FAILED (…, skipped=N)`, Node는 TAP의 `# skipped N`, Cargo는
# `N ignored`를 센다. 기본 출력에는 사유가 없어 사유별 집계는 tools/suite_runner.py로 돈 묶음의 보고서에서만 얻는다
# (docs/prereg/toolchain-quality.md의 "사유별 건너뜀").
SKIP_SUMMARIES = {
    "unittest": re.compile(r"^(?:OK|FAILED) \((?:[^)]*, )?skipped=(\d+)(?:, [^)]*)?\)$", re.MULTILINE),
    "cargo": re.compile(r"^test result: \w+\. \d+ passed; \d+ failed; (\d+) ignored;", re.MULTILINE),
    "node": re.compile(r"^# skip(?:ped)? (\d+)$", re.MULTILINE),
}


LINT_UNSUPPORTED = re.compile(r"^이 컴파일러가 지원하지 않는 경고 \d+개\(검사하지 않음\): (.+)$", re.MULTILINE)


def tool_present(tool):
    """단계가 요구하는 도구가 PATH(clang++는 SALUS_CLANGXX가 있으면 그 값)에서 보이는지 본다."""
    name = (os.environ.get("SALUS_CLANGXX") or "clang++") if tool == "clang++" else tool
    return shutil.which(name) is not None


def missing_tool_declarations(values, runs_stages):
    """`--allow-missing-tool 도구=사유`를 읽는다. (선언 사전, 문제 목록). 문제가 있으면 아무 단계도 실행하지 않는다.
    사유가 없는 선언, 단계가 요구하지 않는 도구, 같은 도구의 두 번 선언, 실제로는 있는 도구의 선언을 거부한다. 마지막 것은
    도구가 있는 환경에서 단계를 피하는 데 이 옵션을 쓰지 못하게 하려는 것이다."""
    declared, problems = {}, []
    if values and not runs_stages:
        problems.append("--allow-missing-tool은 단계를 도는 --full·--fast·--changed·--ci-profile와 함께만 쓴다(기본 검수에는 뺄 단계가 없다)")
    for value in values:
        tool, sep, reason = value.partition("=")
        tool, reason = tool.strip(), reason.strip()
        if not sep or not reason:
            problems.append(f"{value!r}: 사유가 필요하다(도구=사유)")
        elif tool not in KNOWN_TOOLS:
            problems.append(f"{tool!r}: 어느 단계도 요구하지 않는 도구다(가능: {', '.join(KNOWN_TOOLS)})")
        elif tool in declared:
            problems.append(f"{tool}: 두 번 선언했다")
        elif tool_present(tool):
            problems.append(f"{tool}: 이 환경에 있다. 있는 도구가 필요한 단계는 빼지 않는다")
        else:
            declared[tool] = reason
    return declared, problems


def run_stages(stages, declared, progress, runner=None, skip=frozenset(), skip_reason=None):
    """full_stages()의 단계를 차례로 실행해 결과 목록을 돌려준다. 없다고 선언한 도구가 필요한 단계와 빠진 단계의 산출물을
    쓰는 단계는 실행하지 않고 `unavailable`로 남긴 뒤 다음 단계로 간다. 그 밖의 첫 실패·오류에서 멈춘다.
    skip에 든 단계는 실행하지 않고 `skipped`(건너뜀)와 skip_reason으로 남긴다. 건너뜀은 통과도 빠짐도 아니다. 고른 단계가
    아니라 뺄 단계를 받으므로, 단계 대응표에 아직 없는 새 단계는 건너뛰지 않고 실행한다."""
    runner = runner or run_stage
    results, unavailable = [], set()
    for sid, kind, cmd, bin_path in stages:
        if sid in skip:
            results.append({"id": sid, "status": "skipped", "reason": skip_reason})
            continue
        missing = [tool for tool in STAGE_TOOLS.get(sid, ()) if not tool_present(tool)]
        undeclared = [tool for tool in missing if tool not in declared]
        lacking = [prior for prior in STAGE_PREREQUISITES.get(sid, ()) if prior in unavailable]
        if lacking:
            stage = {"id": sid, "status": "unavailable", "requires": lacking,
                     "reason": "선행 단계 없음: " + ", ".join(lacking)}
        elif missing and not undeclared:
            stage = {"id": sid, "status": "unavailable", "missing_tools": missing,
                     "reason": "; ".join(f"{tool} 없음: {declared[tool]}" for tool in missing)}
        elif missing and len(undeclared) < len(missing):
            stage = {"id": sid, "status": "error", "detail": f"{TOOL_GUIDANCE[undeclared[0]]} 없음을 선언하지 않은 도구: "
                                                             f"{', '.join(undeclared)}"}
        else:
            progress(f"{sid} 실행 중")
            stage = timed(runner, sid, kind, cmd, bin_path)
        if stage["status"] == "unavailable":
            stage["detail"] = f"실행하지 않음 · {stage['reason']}"
            progress(f"{sid} 빠짐 · {stage['reason']}")
            unavailable.add(sid)
        results.append(stage)
        if stage["status"] not in ("passed", "unavailable", "skipped"):
            break
    return results


def timed(runner, *args):
    """단계 하나를 실행하고 걸린 시간(초, 소수 첫째 자리)을 결과의 seconds에 더한다. 실행하지 않은 단계(빠짐·건너뜀)에는
    seconds가 없다. 벽시계 시간이라 같은 기계에서 함께 도는 작업의 부하에 따라 달라진다."""
    started = time.monotonic()
    stage = runner(*args)
    stage["seconds"] = round(time.monotonic() - started, 1)
    return stage


def run_stage(sid, kind, argv, binary=None):
    def res(status, detail=None):
        return {"id": sid, "status": status, **({"detail": detail} if detail else {})}
    if kind == "error":
        return res("error", argv)
    missing = [tool for tool in STAGE_TOOLS.get(sid, ()) if not tool_present(tool)]
    if missing:
        return res("error", TOOL_GUIDANCE[missing[0]])
    if kind in ("unittest", "doccheck", "lint") and not (ROOT / argv[2]).is_file():
        return res("error", f"검증 파일을 찾을 수 없습니다. {argv[2]}")
    if kind == "cargo" and not (ROOT / argv[-1]).is_file():
        return res("error", f"Cargo 패키지를 찾을 수 없습니다. {argv[-1]}")
    building = kind in ("build", "archive")
    overrides = dict(STAGE_ENV.get(sid, {}))
    if kind in ("unittest", "node") and binary is not None:
        # 단독 실행용 환경 변수가 검증 대상 빌드와 확장 소스를 바꾸지 않게 한다.
        if not (binary.is_file() and os.access(binary, os.X_OK)):
            return res("error", f"검증 대상 컴파일러를 실행할 수 없습니다: {binary}")
        if kind == "node":
            src = ROOT / "editors/vscode/src"
            overrides.update(SALUS_TEST_COMPILER=str(binary.resolve()),
                             SALUS_TEST_LAUNCH_CONFIG=str(src / "launch-config.cjs"),
                             SALUS_TEST_LANGUAGE_SERVER=str(src / "language-server.cjs"))
        else:
            overrides["SALUS_BIN"] = str(binary.resolve())
    if building and "sanitized-runtime" in argv and not os.environ.get("SALUS_RT_CXX"):
        overrides["SALUS_RT_CXX"] = os.environ.get("SALUS_CLANGXX") or "clang++"
    try:
        rc, log, _ = execute(argv, BUILD_TIMEOUT if building else SUITE_TIMEOUT,
                             merge=True, env={**os.environ, **overrides} if overrides else None)
    except Infra as exc:
        return res("error", str(exc))
    tail = log if len(log) <= LOG_TAIL else "[앞부분 생략]\n" + log[-LOG_TAIL:]
    info = f"$ {shlex.join(argv)}\n종료 코드 {rc}\n{tail.rstrip()}"
    skipped = ({"skipped": sum(map(int, SKIP_SUMMARIES[kind].findall(log)))} if kind in SKIP_SUMMARIES else {})
    if rc != 0:
        setup_error = building or (kind in ("doccheck", "lint") and rc == 2)
        return {**res("error" if setup_error else "failed", info), **({} if setup_error else skipped)}
    if kind == "build" and not (binary.is_file() and os.access(binary, os.X_OK)):
        return res("error", f"빌드는 성공했으나 실행 파일 없음: {binary}\n{info}")
    if kind == "archive" and not binary.is_file():
        return res("error", f"빌드는 성공했으나 런타임 없음: {binary}\n{info}")
    if kind == "lint":
        # 컴파일러가 모르는 경고 이름은 빼고 검사한다(tools/lint.py). 통과한 단계에도 뺀 이름을 남긴다.
        names = [name for line in LINT_UNSUPPORTED.findall(log) for name in line.split(", ")]
        if names:
            return {**res("passed", f"이 컴파일러가 지원하지 않아 검사하지 않은 경고 {len(names)}개: " + ", ".join(names)),
                    "unsupported_warnings": names}
    if kind in TEST_SUMMARIES:
        count = sum(map(int, TEST_SUMMARIES[kind].findall(log)))
        if not count:
            return res("error", f"시험 실행 건수를 확인할 수 없습니다.\n{info}")
        # unittest의 Ran은 건너뜀을 포함한다. 하위 시험까지 합치면 건너뜀이 더 많을 수도 있다.
        if kind == "unittest" and skipped["skipped"] >= count:
            return {**res("unavailable"), "tests": count, **skipped,
                    "reason": f"시험 {count}건 중 실행한 시험 확인 불가(건너뜀 {skipped['skipped']}건)"}
        return {"id": sid, "status": "passed", "tests": count, **skipped}
    return res("passed")


def make(build_dir, *extra):
    jobs = os.environ.get("SALUS_MAKE_JOBS", "").strip()
    jflag = [f"-j{jobs}"] if jobs.isascii() and jobs.isdigit() and int(jobs) > 0 else []
    return ["make", "-C", PROTO_REL, *jflag, f"BUILD_DIR={build_dir}", *extra], PROTO / build_dir / "salus"


# 실행 순서대로 단계와 필요한 도구를 제공한다. 호출자는 앞 단계의 실패를 보존하고, 뒤 시험의 미실행을 통과와 구별한다.
def full_stages(binary):
    """(id, kind, argv, binary)를 순서대로 산출하며, 호출자는 첫 실패에서 멈춘다."""
    py = [sys.executable, "-IB"]
    cli = "tests/prototype/test_cli.py"
    # 처리계 C++의 clang++ 경고 검사다(tools/lint.py). 목적 파일을 만들지 않아 빌드와 무관하고 싸서 맨 앞에 둔다.
    yield "lint", "lint", [sys.executable, "-B", "tools/lint.py"], None
    yield "cli", "unittest", py + [cli, str(binary)], None
    for sid, path in (("frontend-golden", "tests/prototype/test_frontend_golden.py"),
                      ("diagnostics", DIAGNOSTICS_SUITE),
                      ("cli-contract", "tests/prototype/test_cli_contract.py"),
                      ("examples", "tests/prototype/test_examples.py"),
                      ("examples-e2e", "tests/prototype/test_examples_e2e.py"),
                      ("frontend-unit", FRONTEND_UNIT_SUITE)):
        yield sid, "unittest", py + [path, str(binary)], None
    yield "doccheck", "doccheck", [sys.executable, "-B", "tools/doccheck/check.py", "--syntax"], None
    for sid, path in (("doc-tests", "tests/doc/test_doccheck.py"),
                      ("design-syntax", "tests/doc/test_design_syntax.py"),
                      ("guide-examples", "tests/doc/test_guide_examples.py"),
                      ("compiler-examples", "tests/doc/test_compiler_examples.py"),
                      ("m1", "tests/m1/test_unit_oracle.py"),
                      ("m1-hl7-corpus", "tests/m1/test_hl7_corpus.py"),
                      ("m1-hl7-dictionary", "tests/m1/test_hl7_dictionary.py"),
                      ("m1-fhir-corpus", "tests/m1/test_fhir_corpus.py"),
                      ("m1-dicom-corpus", "tests/m1/test_dicom_corpus.py"),
                      ("m1-dicom-dictionary", "tests/m1/test_dicom_dictionary.py"),
                      ("m1-ucum-dictionary", "tests/m1/test_ucum_dictionary.py"),
                      ("m1-hu-oracle", "tests/m1/test_hu_oracle.py"),
                      ("m1-hu-two-paths", "tests/m1/test_hu_two_paths.py"),
                      ("track-m-reproducibility", "tests/m1/test_track_m_reproducibility.py"),
                      ("m1-seed-catalog", "tests/m1/test_seed_catalog.py"),
                      ("m2", "tests/m2/test_equivalence.py"),
                      ("g2-audit", "tests/g2/test_coverage.py"),
                      ("g2-prototype", "tests/g2/test_prototype.py"),
                      ("g2-engines", "tests/g2/test_engines.py"),
                      ("g2-parity", "tests/g2/test_engine_parity.py")):
        yield sid, "unittest", py + [path], None
    # 주장 시험은 이 단계의 빌드를 인자로 받는다. 하네스는 그 시험이 어긋난 기대값과 처리계 동작을 잡는지 본다.
    yield "claims", "unittest", py + ["tests/claims/test_claims.py", str(binary)], None
    yield "claims-evidence", "unittest", py + ["tests/claims/test_claims_evidence.py"], None
    # 결정론적 성능 보장(CL-17 IR 제로 비용, -O0/-O2 안전성, 선형 스케일링, 유계 메모리)을 이 단계의 빌드로 검증한다.
    yield "perf-guarantees", "unittest", py + ["tests/perf/test_perf_guarantees.py", str(binary)], None
    yield "p1b-acceptance", "unittest", py + ["tests/prototype/test_p1b_acceptance.py", str(binary)], None
    yield "supervisor-dev", "unittest", py + ["tests/prototype/test_supervisor_and_dev.py"], None
    yield "compiler-audit-allow", "unittest", py + ["tests/prototype/test_compiler_audit_and_allow.py"], None
    yield "phi-generic", "unittest", py + ["tests/prototype/test_phi_generic.py"], None
    yield "cli-lint-safety-class", "unittest", py + ["tests/prototype/test_cli_lint_and_safety_class.py"], None
    yield "cli-pkg-lock", "unittest", py + ["tests/prototype/test_cli_pkg_lock.py"], None
    yield "editor-formatter-contract", "unittest", py + ["tests/prototype/test_editor_formatter_contract.py"], None
    yield "cli-extern-bindgen", "unittest", py + ["tests/prototype/test_cli_extern_bindgen.py"], None
    yield "coding-parse", "unittest", py + ["tests/prototype/test_coding_parse.py"], None
    yield "cli-sbom-provenance", "unittest", py + ["tests/prototype/test_cli_sbom_provenance.py"], None
    yield "cli-seal-diagnostics", "unittest", py + ["tests/prototype/test_cli_seal_diagnostics.py"], None
    yield "cli-evidence-coverage", "unittest", py + ["tests/prototype/test_cli_evidence_coverage.py"], None
    yield "units-display-entry", "unittest", py + ["tests/prototype/test_units_display_entry.py"], None
    yield "release-output-channels", "unittest", py + ["tests/prototype/test_release_output_channels.py", str(binary)], None
    yield "gateway-product-claims", "unittest", py + ["tests/prototype/test_gateway_product_claims.py"], binary
    yield "scoped-async-borrow", "unittest", py + ["tests/prototype/test_scoped_async_borrow.py"], None
    yield "multiplatform-docker", "unittest", py + ["tests/prototype/test_multiplatform_docker.py"], None
    yield "devcontainer-contract", "unittest", py + ["tests/prototype/test_devcontainer_contract.py"], None
    yield "cli-cross-target", "unittest", py + ["tests/prototype/test_cli_cross_target.py"], None
    yield "semantic-units", "unittest", py + ["tests/prototype/test_semantic_units.py"], None
    yield "release-security", "unittest", py + ["tests/prototype/test_release_security.py"], None
    yield "mir-verify", "unittest", py + ["tests/prototype/test_mir_verify.py", str(binary)], None
    yield "ast-freeze", "unittest", py + ["tests/prototype/test_ast_freeze.py", str(binary)], None
    argv, compiler = make("build", "sanitized-runtime")
    yield "native-runtime", "archive", argv, compiler.with_name("libsalus_rt_sanitized.a")
    yield "native-lifecycle-asan", "unittest", py + ["tests/g2/test_native_lifecycle_asan.py"], None
    yield "g2-linux-evidence-contract", "unittest", py + ["tests/g2/test_g2_evidence_contract.py"], None
    yield "m2-a08-a40", "unittest", py + ["tests/prototype/test_m2_a08_a40.py"], None
    yield "m2-ack-measure", "unittest", py + ["tests/m2/test_ack_measure_summary.py"], None
    yield "g3-linux-evidence-contract", "unittest", py + ["tests/m2/test_g3_evidence_contract.py"], None
    yield "g3b-reconcile-hu", "unittest", py + ["tests/prototype/test_g3b_reconcile_and_hu.py"], None
    yield "m4-gateway-differential", "unittest", py + ["tests/prototype/test_m4_gateway_differential.py"], None
    yield "sbom-sealed-integrity", "unittest", py + ["tests/prototype/test_sbom_sealed_integrity.py"], None
    yield "m5-evidence", "unittest", py + ["tests/prototype/test_m5_and_evidence.py"], None
    yield "cvd-drill", "unittest", py + ["tests/prototype/test_cvd_drill.py"], binary
    yield "qualification-kit", "unittest", py + ["tests/prototype/test_qualification_kit.py"], binary
    yield "g4-review-dossier", "unittest", py + ["tests/prototype/test_g4_review_dossier.py"], binary
    yield "dicom-echo", "unittest", py + ["tests/dicom/test_echo.py", str(binary)], None
    yield "dicom-store", "unittest", py + ["tests/dicom/test_store.py", str(binary)], None
    yield "dicom-query-retrieve", "unittest", py + ["tests/dicom/test_query_retrieve.py", str(binary)], None
    yield "dicom-mwl-acceptance", "unittest", py + ["tests/dicom/test_mwl_acceptance.py", str(binary)], None
    yield "dicom-stgcmt-acceptance", "unittest", py + ["tests/dicom/test_stgcmt_acceptance.py", str(binary)], None
    yield "fhir-ig-acceptance", "unittest", py + ["tests/prototype/test_fhir_ig_acceptance.py", str(binary)], None
    yield "volume-3d-acceptance", "unittest", py + ["tests/prototype/test_volume_3d_acceptance.py", str(binary)], None
    yield "target-approval-contract", "unittest", py + ["tests/g2/test_target_approval_contract.py"], None
    yield "dicom-mpps-acceptance", "unittest", py + ["tests/dicom/test_mpps_acceptance.py", str(binary)], None
    yield "fhirpath-subset-acceptance", "unittest", py + ["tests/prototype/test_fhirpath_acceptance.py", str(binary)], None
    yield "fhir-r5-compat-acceptance", "unittest", py + ["tests/prototype/test_fhir_r5_acceptance.py", str(binary)], None
    yield "process-env-time-io", "unittest", py + ["tests/prototype/test_process_env_time_io.py", str(binary)], None
    yield "filesystem-io", "unittest", py + ["tests/prototype/test_filesystem_io.py", str(binary)], None
    yield "ergonomics-text-dx", "unittest", py + ["tests/prototype/test_ergonomics_text_dx.py", str(binary)], None
    yield "map-and-json", "unittest", py + ["tests/prototype/test_map_and_json.py", str(binary)], None
    yield "native-extern-c", "unittest", py + ["tests/prototype/test_native_extern_c.py", str(binary)], None
    yield "general-net-and-stdlib", "unittest", py + ["tests/prototype/test_general_net_and_stdlib.py", str(binary)], None
    yield "sqlite-and-gateway-live", "unittest", py + ["tests/prototype/test_sqlite_and_gateway_live.py", str(binary)], None
    yield "rt-pool-abi", "unittest", py + ["tests/prototype/test_rt_pool_abi.py", str(binary)], None
    yield "rt-exec-abi", "unittest", py + ["tests/prototype/test_rt_exec_abi.py", str(binary)], None
    yield "rt-tls-http-abi", "unittest", py + ["tests/prototype/test_rt_tls_http_abi.py", str(binary)], None
    yield "rt-framing-abi", "unittest", py + ["tests/prototype/test_rt_framing_abi.py", str(binary)], None
    yield "rt-db-crash-recovery", "unittest", py + ["tests/prototype/test_rt_db_crash_recovery.py", str(binary)], None
    yield "rt-observability-abi", "unittest", py + ["tests/prototype/test_rt_observability_abi.py", str(binary)], None
    yield "rt-pacs-bridge-abi", "unittest", py + ["tests/prototype/test_rt_pacs_bridge_abi.py", str(binary)], None
    yield "kcenon-live-link", "unittest", py + ["tests/prototype/test_kcenon_live_link.py", str(binary)], None
    yield "build-autolink", "unittest", py + ["tests/prototype/test_build_autolink.py", str(binary)], None
    yield "i64-arithmetic", "unittest", py + ["tests/prototype/test_i64_arithmetic.py", str(binary)], None
    yield "pkg-lock-imports", "unittest", py + ["tests/prototype/test_pkg_lock_imports.py", str(binary)], None
    yield "cli-lsp", "unittest", py + ["tests/prototype/test_cli_lsp.py", str(binary)], None
    yield "u32-and-bitwise", "unittest", py + ["tests/prototype/test_u32_and_bitwise.py", str(binary)], None
    yield "stage7-primitives", "unittest", py + ["tests/prototype/test_stage7_primitives.py", str(binary)], None
    yield "stage7-slices", "unittest", py + ["tests/prototype/test_stage7_slices.py", str(binary)], None
    yield "stage7-phi-ownership", "unittest", py + ["tests/prototype/test_stage7_phi_ownership.py", str(binary)], None
    yield "phase2c-box-vec-ptr-json", "unittest", py + ["tests/prototype/test_phase2c_box_vec_ptr_json.py", str(binary)], None
    yield "phase3-secret-phi-dogfooding", "unittest", py + ["tests/prototype/test_phase3_secret_phi_dogfooding.py", str(binary)], None
    yield "phase4-tcb-coverage", "unittest", py + ["tests/prototype/test_phase4_tcb_coverage.py", str(binary)], None
    yield "stdlib-codec-datetime", "unittest", py + ["tests/prototype/test_stdlib_codec_datetime_worker.py", str(binary)], None
    yield "stdlib-crypto-and-doc", "unittest", py + ["tests/prototype/test_stdlib_crypto_and_doc.py", str(binary)], None
    yield "stdlib-path-cli", "unittest", py + ["tests/prototype/test_stdlib_path_cli.py", str(binary)], None
    for sid, path in (
        ("cli-modules-fmt", "tests/prototype/test_cli_modules_fmt.py"),
        ("cli-repl", "tests/prototype/test_cli_repl.py"),
        ("cli-repl-native", "tests/prototype/test_cli_repl_native.py"),
        ("cli-debug-reload", "tests/prototype/test_cli_debug_reload.py"),
        ("cli-record-interrupted", "tests/prototype/test_cli_record_interrupted.py"),
        ("cli-lang-core", "tests/prototype/test_cli_lang_core.py"),
        ("cli-record-revision", "tests/prototype/test_cli_record_revision.py"),
        ("cli-record-resume", "tests/prototype/test_cli_record_resume.py"),
    ):
        yield sid, "unittest", py + [path, str(binary)], None
    for sid, inputs in REGRESSION_SUITES.items():
        yield sid, "unittest", py + [inputs[0]], binary if "clang++" in STAGE_TOOLS.get(sid, ()) else None
    # 위해 통제 문장의 구절별 수용 시나리오(tests/acceptance/*.feature)를 이 단계의 빌드로 세 실행기에서 실행한다.
    yield "acceptance", "unittest", py + ["tests/acceptance/test_acceptance.py", str(binary)], None
    for sid, path in (("claims-harness", "tests/claims/test_claims_harness.py"),
                      ("g1-comparison", "tests/prototype/test_g1_comparison.py"),
                      ("suite-registry", "tests/verify/test_suite_registry.py"),
                      # 층 1 커버리지·소스 변이 도구(tools/coverage.py, tools/mutate.py)의 요약·분류 로직이다.
                      # 도구 자체는 별도 명령이며 계측 빌드나 변이 실행을 이 단계에서 하지 않는다.
                      ("coverage-tool", "tests/verify/test_coverage_tool.py"),
                      ("mutate-tool", "tests/verify/test_mutate_tool.py"),
                      # 수용 시나리오 실행기(tools/acceptance.py)의 파서·태그 검사·집계다. 가짜 처리계로 돈다.
                      ("acceptance-tool", "tests/verify/test_acceptance_tool.py"),
                      # 품질 지표 수집(tools/quality.py)의 파서·출처 표시·비교다. 수집 자체는 별도 명령이다.
                      ("quality-tool", "tests/verify/test_quality_tool.py")):
        yield sid, "unittest", py + [path], None
    try:
        asan_dir = tempfile.TemporaryDirectory(prefix="build-verify-", dir=PROTO)
    except OSError as exc:
        yield "sanitizer-build", "error", f"새니타이저 빌드 디렉터리를 만들 수 없음: {exc}", None
        return
    with asan_dir as tmp:
        argv, asan = make(Path(tmp).name, SANITIZER_FLAGS, "all", "sanitized-runtime")
        yield "sanitizer-build", "build", argv, asan
        yield "sanitizer-cli", "unittest", py + [cli, str(asan)], None
        yield "sanitizer-diagnostics", "unittest", py + [DIAGNOSTICS_SUITE, str(asan)], None
        yield "sanitizer-frontend", "unittest", py + [FRONTEND_UNIT_SUITE, str(asan)], None
        yield "sanitizer-engines", "unittest", py + ["tests/g2/test_engines.py", str(asan), "--sanitize-native"], None
    yield "rust", "cargo", ["cargo", "test", "--locked", "--manifest-path",
                            "review/prototype-rust/Cargo.toml"], None
    yield "m2-live", "unittest", py + ["tests/m2/test_rehearsal.py"], None
    yield "m2-salus", "unittest", py + ["tests/m2/test_salus.py"], None
    yield "m2-network", "unittest", py + ["tests/m2/test_network.py"], None
    yield "m2-restart", "unittest", py + ["tests/m2/test_restart.py"], None
    yield "comparison", "unittest", py + ["tests/prototype/test_comparison.py"], None
    yield "pilot", "unittest", py + ["tests/prototype/test_pilot.py"], None
    yield "ai-authoring", "unittest", py + ["tests/prototype/test_ai_authoring.py"], None
    node = ["node", "--test", "--test-reporter=tap"]
    for sid, suites in (("editor-lint", ("lint",)), ("debug-adapter", ("debug", "replay")),
                        ("test-explorer", ("testing",)), ("editor-modules", ("grammar", "launch", "modules", "navigation"))):
        yield sid, "node", node + [f"editors/vscode/test/{name}.test.cjs" for name in suites], binary
    yield "verify-tests", "unittest", py + ["tests/verify/test_verify.py"], None


def resolve_ci_profile(name, binary=None):
    """CI_PROFILES[name]과 선행 단계를 full_stages() 순서대로 해석해 단계·시험 목록을 돌려준다."""
    if name not in CI_PROFILES:
        raise ValueError(f"알 수 없는 CI 프로필: {name}")
    chosen = set(CI_PROFILES[name])
    chosen |= {prior for sid in chosen for prior in STAGE_PREREQUISITES.get(sid, ())}
    target = Path(binary) if binary is not None else Path("salus")
    resolved = []
    with tempfile.TemporaryDirectory(prefix="salus-profile-") as scratch:
        prev_proto = globals()["PROTO"]
        globals()["PROTO"] = Path(scratch)
        try:
            with closing(full_stages(target)) as stages:
                for sid, kind, argv, _ in stages:
                    if sid not in chosen:
                        continue
                    suite = next(
                        (arg for arg in argv if isinstance(arg, str) and arg.endswith(".py")),
                        None,
                    ) if isinstance(argv, list) else None
                    resolved.append({"id": sid, "kind": kind, "suite": suite})
        finally:
            globals()["PROTO"] = prev_proto
    return resolved


def _makefile_test_suites(root):
    makefile = root / "compiler/prototype/Makefile"
    if not makefile.is_file():
        return set()
    lines = makefile.read_text(encoding="utf-8").splitlines()
    in_test = False
    found = set()
    for line in lines:
        if re.match(r"^test\s*:", line):
            in_test = True
            continue
        if in_test:
            if line.startswith("\t"):
                for match in re.finditer(r"([A-Za-z0-9_./-]*(?:tests|review)/[A-Za-z0-9_./-]+test_[A-Za-z0-9_]+\.py)", line):
                    norm = os.path.normpath(os.path.join("compiler/prototype", match.group(1))).replace("\\", "/")
                    if norm.startswith(("tests/", "review/")):
                        found.add(norm)
            elif line.strip() and not line.lstrip().startswith("#"):
                break
    return found


def workflow_covered_suites(root=ROOT):
    """각 GitHub Actions 워크플로가 실제로 실행하는 tests/**/test_*.py 및 review/**/test_*.py 집합을 돌려준다."""
    wf_dir = Path(root) / ".github/workflows"
    covered = {}
    if not wf_dir.is_dir():
        return covered
    direct_re = re.compile(r"(?:^|[^A-Za-z0-9_./-])((?:tests|review)/[A-Za-z0-9_./-]*test_[A-Za-z0-9_]+\.py)\b")
    discover_re = re.compile(r"\bunittest\s+discover\b([^\n]+)")
    profile_re = re.compile(r"--ci-profile\s+[\"']?([A-Za-z0-9_-]+)[\"']?")
    make_test_re = re.compile(r"\bmake\b[^\n]*-C\s+compiler/prototype[^\n]*\btest\b")
    makefile_suites = None
    for path in sorted(wf_dir.glob("*.yml")):
        raw = path.read_text(encoding="utf-8")
        # Trigger path filters (e.g. `paths:\n - "tests/..."`) do not execute suites; strip them before scanning.
        non_filter_lines = []
        in_paths_indent = None
        for line in raw.splitlines():
            stripped = line.lstrip()
            indent = len(line) - len(stripped)
            if in_paths_indent is not None:
                if not stripped or stripped.startswith("#"):
                    continue
                if indent > in_paths_indent and stripped.startswith("-"):
                    continue
                in_paths_indent = None
            if re.match(r"^\s*paths\s*:\s*$", line):
                in_paths_indent = indent
                continue
            non_filter_lines.append(line)
        joined = re.sub(r"\\\r?\n\s*", " ", "\n".join(non_filter_lines))
        suites = {m.group(1) for m in direct_re.finditer(joined)}
        for m in discover_re.finditer(joined):
            tail = m.group(1)
            s_m = re.search(r"(?:^|\s)-s\s+[\"']?([^\s\"']+)[\"']?", tail)
            if not s_m:
                continue
            p_m = re.search(r"(?:^|\s)-p\s+[\"']?([^\s\"']+)[\"']?", tail)
            pattern = p_m.group(1) if p_m else "test*.py"
            base = Path(root) / s_m.group(1)
            if base.is_dir():
                for candidate in base.rglob(pattern):
                    if candidate.is_file() and candidate.name.startswith("test_") and candidate.suffix == ".py" \
                            and "__pycache__" not in candidate.parts:
                        suites.add(candidate.relative_to(root).as_posix())
        for m in profile_re.finditer(joined):
            prof = m.group(1)
            if prof in CI_PROFILES:
                for item in resolve_ci_profile(prof):
                    if item["suite"] and item["suite"].startswith(("tests/", "review/")):
                        suites.add(item["suite"])
        if make_test_re.search(joined):
            if makefile_suites is None:
                makefile_suites = _makefile_test_suites(Path(root))
            suites |= makefile_suites
        covered[path.name] = suites
    return covered


LABEL = {"passed": "통과", "failed": "실패", "error": "오류",
         "partial": "일부 시험 대기", "design_only": "설계 연결만 확인", "not_run": "미실행",
         "unavailable": "빠짐", "incomplete": "통과(빠진 단계 있음)",
         "skipped": "건너뜀", "selective": "통과(건너뛴 단계 있음)"}
# incomplete는 실행한 시험이 통과했으나 도구 부재나 전체 건너뜀 등으로 빠진 단계가 있는 --full 실행이다. status와
# 최상위 unavailable_stages로 전체 통과(passed)와 구별한다. selective는 --fast·--changed가 고르지 않아 건너뛴 단계가 있는
# 실행이다. 실행한 단계가 모두 통과하면 종료 코드는 0이고, 빠진 단계가 함께 있어도 selective다(unavailable_stages에 남는다).
# 둘 다 전체 검증의 통과(passed)가 아니다.
CODE = {"passed": 0, "incomplete": 0, "selective": 0, "partial": 0, "design_only": 0, "failed": 1, "error": 2}


def hazard_cases(rep, selected):
    """형식 통제 항목을 읽고 해당 Salus 픽스처를 검사한 뒤 실행 가능한 사례를 선택한다."""
    case_ids = {case.id for case in CASES}
    if len(case_ids) != len(CASES):
        raise Infra("tools/verify.py: 중복된 검수 사례 ID가 있습니다.")
    rows = hazards.load(ROOT, case_ids)
    if selected is not None:
        rows = [row for row in rows if row["id"] == selected]
        if not rows:
            raise Infra(f"spec/p0-hazards.md: 등록되지 않은 위해 ID {selected!r}")
    paths = sorted({path for row in rows for path in row["fixtures"]})
    snippets = [scan.Snippet(path, 1, "file", scan.split_lines((ROOT / path).read_text(encoding="utf-8")))
                for path in paths]
    syntax, issues = design_examples.check(ROOT, snippets)
    rep["hazard_syntax"] = syntax
    if issues:
        detail = "\n".join(f"{issue['path']}:{issue['line']}:{issue['column']}: {issue['message']}"
                           for issue in issues)
        raise Infra(detail)
    rep["hazards"] = rows
    if selected is not None and rep["mode"] != "full":
        linked = set(rows[0]["cases"])
        return [case for case in CASES if case.id in linked]
    return CASES


# 위해 행에 연결된 사례의 실제 상태를 모은다. 설계 문법만 확인한 항목과 실행으로 관찰한 통제는 증거 수준이 다르다.
def summarize_hazards(rep):
    results = {case["id"]: case["status"] for case in rep["cases"]}
    direct_sources = {case.id: case.src for case in CASES if case.fix is None}
    for row in rep["hazards"]:
        covered = {direct_sources.get(case) for case in row["cases"]}
        row["planned_fixtures"] = [path for path in row["fixtures"] if path not in covered]
        states = {results.get(case, "not_run") for case in row["cases"]}
        row["status"] = next((state for state in ("error", "failed", "not_run", "passed")
                              if state in states), "design_only")
        if row["status"] == "passed" and row["planned_fixtures"]:
            row["status"] = "partial"


def print_console(rep, expected_cases):
    mode = {"full": "전체", "quick": "기본", "hazard": "위해 통제", "fast": "빠른",
            "changed": "변경 기반", "ci-profile": "CI 프로필"}[rep["mode"]]
    print(f"Salus 시제품 {mode} 검증")
    if rep["git_head"]:
        print(f"기준 커밋  {rep['git_head']}")
    selection = rep.get("selection") or {}
    if selection.get("kind") == "changed":
        paths = selection["changed_paths"]
        print(f"비교 기준  {selection['base']} ({selection['base_commit'][:7]}) · 바뀐 경로 {len(paths)}개")
        for path in paths[:20]:
            print(f"  {path}")
        if len(paths) > 20:
            print(f"  … 외 {len(paths) - 20}개")
        if selection.get("warning"):
            print(f"경고 · {selection['warning']}")
        if selection["full_reason"]:
            print(f"전체 실행 · {selection['full_reason']}")
        else:
            print(f"고른 단계 {len(selection['stages'])}개 · 나머지 {len(STAGE_INPUTS) - len(selection['stages'])}개는 건너뜀")
    skipped = {}
    for stage in rep["stages"]:
        if stage["status"] == "skipped":
            skipped.setdefault(stage["reason"], []).append(stage["id"])
            continue
        if "tests" in stage:
            skip_n = stage.get("skipped", 0)
            count = f"  ({stage['tests']}건, 건너뜀 {skip_n}건)" if skip_n > 0 else f"  ({stage['tests']}건)"
        else:
            count = ""
        took = f"  {stage['seconds']:.1f}초" if "seconds" in stage else ""
        print(f"{LABEL[stage['status']]}  {stage['id']}{count}{took}")
        if "detail" in stage:
            print(stage["detail"])
    for reason, ids in skipped.items():
        print(f"{LABEL['skipped']}  {len(ids)}개 · {reason}\n  " + ", ".join(ids))
    if rep["cases"]:
        print("\n검수 사례")
    for case in rep["cases"]:
        obs = {o["phase"]: o for o in case["observations"]}
        codes = "  ".join(f"{p}={o['returncode']}" for p, o in obs.items())
        print(f"{LABEL[case['status']]}  {case['id']:<16} {codes}".rstrip())
        if "detail" in case:
            print(case["detail"])
        elif "combined" in obs:
            print(block(obs["combined"]["stdout"]))
        else:
            for stream in ("stdout", "stderr"):
                if obs["run"][stream]:
                    print(block(obs["run"][stream]))
    passed = sum(c["status"] == "passed" for c in rep["cases"])
    case_summary = f"검수 사례 {passed}/{expected_cases}건 통과" if expected_cases else "실행한 시제품 사례 없음"
    took = f" · {rep['seconds']:.1f}초" if "seconds" in rep else ""
    if "cases_seconds" in rep:
        took += f"(사례 {rep['cases_seconds']:.1f}초)"
    print(f"\n자동 검증 {LABEL[rep['status']]} · {case_summary}{took}")
    if rep["hazards"]:
        counts = {state: sum(row["status"] == state for row in rep["hazards"]) for state in LABEL}
        print("P0 위해 통제 · " + " · ".join(f"{LABEL[state]} {n}건" for state, n in counts.items() if n))
        for row in rep["hazards"]:
            if rep.get("selected_hazard") or row["status"] in ("error", "failed"):
                print(f"{row['id']} {row['feature']} · {LABEL[row['status']]}\n  {row['control']}")
                references = [*row["claims"], *row["fixtures"], *("case:" + case for case in row["cases"])]
                print("  검증 ID  " + ", ".join(references))
    review = rep["recorded_technical_review"]
    if review:
        print(f"시니어 승인 · {review['reviewed_commit'][:7]}의 시제품 시험 결과 "
              f"({review['reviewed_on']}) · {review['record']}")
    print("사람 판단 대기 · 위해와 통제의 충분성, 정수 계산의 직관성, 진단의 이해도, 파일럿 비교 조건의 공정성")
    if rep.get("skipped_stages"):
        print(f"선택 실행 · 건너뛴 단계 {len(rep['skipped_stages'])}개. 전체 검증(--full)의 통과가 아니다. "
              "올리기 전 마지막 확인은 --full로 한다")
    if rep["unavailable_stages"]:
        names = ", ".join(s["id"] for s in rep["unavailable_stages"])
        if rep["mode"] == "ci-profile":
            print(f"CI 프로필 실패 · 필수 단계 {len(rep['unavailable_stages'])}개 빠짐({names})")
        else:
            print(f"부분 실행 · 빠진 단계 {len(rep['unavailable_stages'])}개({names}). 관문 판정의 근거가 아니다")
    partial = rep.get("partial_skip_stages") or []
    if partial:
        total_skipped = sum(s["skipped"] for s in partial)
        detail = ", ".join(f"{s['id']}={s['skipped']}/{s['tests']}" for s in partial)
        print(f"부분 건너뜀 · {len(partial)}개 단계에서 {total_skipped}건 건너뜀 ({detail})")


def anchor_caller_tools():
    """호출자가 고른 SALUS_CLANGXX를 시작한 디렉터리 기준으로 고정한다. 도구 사전 검사(run_stage)는 호출자의 작업
    디렉터리에서 하고 사례·단계는 저장소 루트(cwd=ROOT)에서 실행하므로, 경로 구분자가 든 상대 경로는 시작할 때 절대
    경로로 바꿔 자식 환경에 넘긴다. 구분자가 없는 이름은 PATH에서 찾으므로 그대로 둔다(salus는 posix_spawnp로 실행한다)."""
    value = os.environ.get("SALUS_CLANGXX", "")
    if not os.path.isabs(value) and any(sep in value for sep in {os.sep, os.altsep} - {None}):
        os.environ["SALUS_CLANGXX"] = os.path.join(os.getcwd(), value)


def main(argv=None):
    started = time.monotonic()
    anchor_caller_tools()
    ap = argparse.ArgumentParser(add_help=False, description=(
        "Salus 시제품을 빌드하고 검수 사례를 실행합니다. 종료 코드는 통과 0, "
        "기대값 불일치나 회귀 실패 1, 검증 환경 오류 2입니다. --full에서는 도구 부재나 전체 건너뜀으로 빠진 단계가 있는 "
        "통과도 0(status=incomplete)이지만, 명시적 --ci-profile은 필수 단계가 unavailable이면 종료 코드 1(status=failed)로 "
        "실패하며 부분 건너뜀 건수도 별도 보고합니다. --fast·--changed로 건너뛴 단계가 있는 통과는 0(status=selective)입니다."))
    ap.add_argument("-h", "--help", action="help", help="이 도움말을 보여 주고 종료")
    tier = ap.add_mutually_exclusive_group()
    tier.add_argument("--full", action="store_true",
                      help="사례 통과 후 회귀 단계를 순서대로 실행 (첫 실패에서 중단, 빠짐은 실패가 아님)")
    tier.add_argument("--fast", action="store_true",
                      help="수정할 때마다 돌릴 빠른 검증: 사례 통과 후 " + ", ".join(FAST_STAGES)
                           + " 단계만 실행하고 나머지는 건너뜀으로 남긴다")
    tier.add_argument("--changed", action="store_true",
                      help="사례 통과 후 바뀐 경로(--base...HEAD, 커밋하지 않은 변경, 새 파일)가 입력에 걸리는 회귀 단계만 "
                           "실행한다. 검증 도구·빌드 정의나 대응표에 없는 경로가 바뀌면 전체를 돈다")
    tier.add_argument("--ci-profile", choices=tuple(CI_PROFILES), metavar="NAME",
                      help="CI 검증 프로필(" + ", ".join(CI_PROFILES) + ")의 단계만 실행한다")
    ap.add_argument("--list-profile", choices=tuple(CI_PROFILES), metavar="NAME",
                    help="CI 프로필의 단계와 시험 목록을 JSON으로 출력하고 종료")
    ap.add_argument("--base", metavar="REF", help="--changed의 비교 기준(기본: origin/develop, 없으면 develop)")
    ap.add_argument("--hazard", metavar="ID", help="P0 위해 통제 하나와 연결된 사례 확인. --full과 함께 쓰면 전체 회귀 후 해당 통제를 표시")
    ap.add_argument("--json", action="store_true", help="표준 출력에 JSON 보고서 하나만 출력")
    ap.add_argument("--allow-missing-tool", action="append", default=[], metavar="도구=사유",
                    help="--full에서 이 기계에 없는 도구(" + ", ".join(KNOWN_TOOLS) + ")가 필요한 단계를 사유와 함께 "
                         "빼고(빠짐) 나머지를 돈다. 여러 번 쓸 수 있다. 사유가 없거나 도구가 실제로 있으면 거부한다")
    args = ap.parse_args(argv)
    if args.list_profile:
        if args.full or args.fast or args.changed or args.ci_profile or args.hazard is not None or args.base is not None:
            ap.error("--list-profile은 다른 실행 모드 옵션과 함께 쓰지 않는다")
        sys.stdout.write(json.dumps({"profile": args.list_profile, "stages": resolve_ci_profile(args.list_profile)},
                                    ensure_ascii=False) + "\n")
        return 0
    if args.hazard is not None and (args.fast or args.changed or args.ci_profile):
        ap.error("--hazard는 --fast·--changed·--ci-profile과 함께 쓰지 않는다(--full --hazard ID는 된다)")
    if args.base is not None and not args.changed:
        ap.error("--base는 --changed와 함께만 쓴다")
    def progress(message):
        if not args.json:
            print(message, file=sys.stderr, flush=True)

    mode = "hazard" if args.hazard is not None else "quick"
    if args.ci_profile:
        mode = "ci-profile"
    else:
        mode = next((name for name in ("full", "fast", "changed") if getattr(args, name)), mode)
    rep = {"mode": mode, "status": "passed",
           "git_head": git_head(), "date": date.today().isoformat(), "human_review": "pending",
           "recorded_technical_review": recorded_technical_review(), "cases": [], "stages": [],
           "hazards": [], "selected_hazard": args.hazard, "declared_missing_tools": [], "unavailable_stages": []}

    runs_stages = mode in ("full", "fast", "changed", "ci-profile")
    declared, problems = missing_tool_declarations(args.allow_missing_tool, runs_stages)
    rep["declared_missing_tools"] = [{"tool": tool, "reason": reason} for tool, reason in declared.items()]
    cases, skip = (), frozenset()
    if problems:
        rep["stages"].append({"id": "missing-tools", "status": "error",
                              "detail": "--allow-missing-tool: " + "; ".join(problems)})
    elif mode == "fast":
        skip = skipped_for(FAST_STAGES)
        rep["selection"] = {"kind": "fast", "stages": list(FAST_STAGES)}
    elif mode == "changed":
        try:
            base, commit, paths = changed_paths(args.base)
        except Infra as exc:
            rep["stages"].append({"id": "changed-paths", "status": "error", "detail": str(exc)})
        else:
            chosen, full_reason, matched = select_for_changes(list(STAGE_INPUTS), paths)
            skip = skipped_for(chosen)
            rep["selection"] = {"kind": "changed", "base": base, "base_commit": commit, "changed_paths": paths,
                                "full_reason": full_reason, "matched": matched,
                                "stages": [sid for sid in STAGE_INPUTS if sid in chosen]}
            if not paths:
                rep["selection"]["warning"] = (f"{base}와 비교해 바뀐 경로가 없다. 늘 도는 단계만 돈다. "
                                               "비교 기준(--base)이 맞는지 확인한다")
    elif mode == "ci-profile":
        chosen = set(CI_PROFILES[args.ci_profile])
        chosen |= {prior for sid in chosen for prior in STAGE_PREREQUISITES.get(sid, ())}
        skip = skipped_for(chosen)
        rep["selection"] = {"kind": "ci-profile", "profile": args.ci_profile,
                            "stages": [sid for sid in STAGE_INPUTS if sid in chosen]}
    if runs_stages and not rep["stages"] and "editor-modules" not in skip and "node" not in declared:
        try:
            if not tool_present("node"):
                raise Infra(NODE_GUIDANCE)
            rc, log, _ = execute(["node", "editors/vscode/scripts/check-test-deps.cjs"], PROBE_TIMEOUT, merge=True)
            if rc:
                raise Infra(log.strip() or f"VS Code 시험 환경 검사 종료 코드 {rc}")
        except Infra as exc:
            rep["stages"].append({"id": "editor-dependencies", "status": "error", "detail": str(exc)})
    if not problems and not any(s["status"] == "error" for s in rep["stages"]):
        try:
            cases = hazard_cases(rep, args.hazard)
        except (Infra, hazards.MatrixError, OSError, UnicodeError) as exc:
            rep["stages"].append({"id": "hazard-links", "status": "error", "detail": str(exc)})
    if cases:
        progress("시제품 빌드 중")
        build_argv, binary = make("build")
        rep["stages"].append(timed(run_stage, "build", "build", build_argv, binary))
    if cases and rep["stages"][-1]["status"] == "passed":
        progress(f"검수 사례 {len(cases)}건 실행 중")
        try:
            cases_started = time.monotonic()
            with tempfile.TemporaryDirectory(prefix="salus-verify-") as tmp:
                multi_engine = rep["mode"] == "hazard"
                rep["cases"] = [evaluate(c, binary, Path(tmp), multi_engine=multi_engine) for c in cases]
            rep["cases_seconds"] = round(time.monotonic() - cases_started, 1)
            if runs_stages and all(c["status"] == "passed" for c in rep["cases"]):
                with closing(full_stages(binary)) as stages:
                    rep["stages"].extend(run_stages(stages, declared, progress, skip=skip,
                                                    skip_reason=SKIP_REASONS.get(mode)))
        except OSError as exc:
            rep["stages"].append({"id": "temporary-files", "status": "error", "detail": str(exc)})

    summarize_hazards(rep)
    rep["unavailable_stages"] = [{key: s[key] for key in ("id", "reason", "missing_tools", "requires") if key in s}
                                 for s in rep["stages"] if s["status"] == "unavailable"]
    rep["partial_skip_stages"] = [{"id": s["id"], "tests": s["tests"], "skipped": s["skipped"]}
                                  for s in rep["stages"] if s["status"] == "passed" and s.get("skipped", 0) > 0]
    rep["skipped_stages"] = [{"id": s["id"], "reason": s["reason"]} for s in rep["stages"] if s["status"] == "skipped"]
    failed_stage = next((s for s in rep["stages"] if s["status"] not in ("passed", "unavailable", "skipped")), None)
    rep["status"] = (failed_stage["status"] if failed_stage else
                     max((c["status"] for c in rep["cases"]), key=CODE.get, default="design_only"))
    if not failed_stage and rep["mode"] == "hazard":
        rep["status"] = rep["hazards"][0]["status"]
    if rep["unavailable_stages"] and rep["status"] == "passed":
        rep["status"] = "failed" if rep["mode"] == "ci-profile" else "incomplete"
    if rep["skipped_stages"] and rep["status"] in ("passed", "incomplete"):
        rep["status"] = "selective"
    rep["seconds"] = round(time.monotonic() - started, 1)
    if args.json:
        sys.stdout.write(json.dumps(rep, ensure_ascii=False) + "\n")
    else:
        print_console(rep, len(cases))
    return CODE[rep["status"]]


if __name__ == "__main__":
    sys.exit(main())
