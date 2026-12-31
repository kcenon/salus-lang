# Salus Project Rules

These workspace rules apply to all changes in `kcenon/salus-lang`. Where any generic global rule defaults to squash-merging into every branch, **Section 1 below takes precedence for `develop -> main` promotions** so the milestone history on `main` stays connected to `develop`.

## Overview

Salus is a safety-first systems programming language targeting medical software (networking, HL7/FHIR, DICOM/PACS, and 3D spatial safety). The repository hosts the language design specification, bilingual documentation, and a self-contained C++20 compiler prototype with three execution engines:

- **MIR VM & source debugger** (default `salus run`, `salus test`, and `salus repl`, `salus run --engine mir`, `salus debug`, DAP, encrypted `.salrec` record/replay)
- **LLVM native AOT compiler** (`salus build [--release]`, `salus run --engine native`, `salus emit-llvm`)
- **Frozen AST comparison interpreter** (`salus run --engine ast`, `salus repl --engine ast`, `--engines=both`, `salus verify` on the frozen subset; see [ADR-017](docs/adr/adr-017-execution-engine-consolidation.md))

Current ecosystem deliverables in the prototype:

- `compiler/prototype/`: Zero-dependency C++20 compiler frontend, MIR VM, LLVM IR emitter, and C++20/C99 native runtime archive (`libsalus_rt.a`: 23 C++20 runtime core sources + Monocypher C99), paired with standalone C99 stdlib shims (`stdlib/salus/*_shim.c`)
- `stdlib/salus/`: 24 standard library modules across pure core, synthetic clinical protocols, and runtime-backed systems
- `runtime/`: Standalone C99 ABI headers (`runtime/abi/salus_rt_*.h`) and opt-in C++20 live-link adapters for `kcenon/*` ecosystem libraries (`--backend kcenon`, pinned to upstream `main` SHAs in `runtime/adapters/kcenon.lock.json`)
- `editors/vscode/`: VS Code / Antigravity extension (`0.3.0` pre-release aligned with `VERSION` `0.3.0-alpha.1`)
- `VERSION`: Single authoritative toolchain version string (`0.3.0-alpha.1`)
- `docs/`, `spec/`, `tools/`: Language specification, Track L/M pre-registration gates, claim ledger ([spec/claims.md](spec/claims.md)), and verification scripts

## Quick Build & Test

```bash
# Build compiler prototype (outputs compiler/prototype/build/salus)
make -C compiler/prototype all

# Single-file check and 3-engine differential tests
./compiler/prototype/build/salus check examples/prototype.sal
./compiler/prototype/build/salus test --engines=both examples/logic.sal

# Default quick verification (add --full for all verification stages) and guardrails
python3 -IB tools/verify.py
python3 -IB tools/check_boundary.py
python3 -IB tools/kcenon_deps.py --verify-lock
python3 -IB tools/doccheck/check.py --syntax
python3 -IB tools/doccheck/terminology.py
python3 -IB tools/audit_action_pins.py --check-sha
```

## 1. Branching and Merge Policy

- **Protected branches (`develop`, `main`)**: Never direct-push or force-push to `develop` or `main`. Every change enters through a Pull Request after all CI checks pass.
- **Feature / Fix / Docs / Chore PRs (`<topic>` -> `develop`)**:
  - Branch from `develop` (`feat/*`, `fix/*`, `docs/*`, `ci/*`, `chore/*`).
  - Use **squash merge ONLY**: `gh pr merge <pr> --squash --delete-branch`.
  - Keep `develop` linear with one clean commit per PR.
- **Milestone / Release Promotion PRs (`develop` -> `main`)**:
  - Use **regular merge commit ONLY**: `gh pr merge <pr> --merge`.
  - **NEVER** use `--squash`, **NEVER** use `--rebase`, and **NEVER** use `--delete-branch` (never delete `develop`).
  - **Rationale**: `main` was rebuilt on 2026-12-18 (`7160158`, Milestone `M13`) as a chronological `--no-ff` milestone merge chain rooted in `develop` (`0a49604`..`57b370e`). Preserving two parents on every `develop -> main` promotion keeps `merge-base(main, develop)` equal to the promoted `develop` HEAD, ensures `git log --first-parent main` reads as a concise milestone ledger, and prevents future history divergence.
  - **Milestone commit format** (continuing sequentially after `M13`):

```text
milestone(MXX): <Official Phase/Gate/Decision Name> - <Key Deliverable>

Milestone: MXX - <Name>
Phase / Gate: <Official Track L / Gate Status>
Source develop commit: <short-sha>
Included commits: <count> (<prev-short>..<short-sha>)

Key deliverables:
- <deliverable 1>
- <deliverable 2>
```

## 2. Commit, PR, and Issue Policy

- Use **pure 7-bit ASCII English** for all git commit messages, PR titles, PR bodies, and GitHub issue titles/comments (`assert all(ord(c) < 128 for c in text)`).
- Do not include AI attribution prose or `Co-Authored-By` trailers in commits, PRs, or GitHub issues.
- Keep `CONTRIBUTING.md` and this file aligned whenever branch or release conventions change; see [CONTRIBUTING.md](CONTRIBUTING.md).

## 3. CI Gate and Failure Handling

- Run [local macOS verification](CONTRIBUTING.md#local-macos-verification) for every ready same-repository PR into `develop` and for `develop -> main`. After updating `develop`, check any open promotion for a new merge candidate. Use the trusted Mac controller outside the checkout. Require both `salus/macos-isolated` and the read-only PR check for the exact candidate.

- A PR or task is **NOT complete** while any `gh pr checks` entry is failing, cancelled, pending, or incomplete.
- Follow the **3-fail rule**: stop and propose alternatives after 3 identical failures. Do not run blind retry loops on hosted runner capacity timeouts.

## 4. Engineering Guardrails and Local Verification

Before pushing a branch to `origin`, run the relevant checks locally:

- **Zero-Python runtime core boundary**:
  - `python3 -IB tools/check_boundary.py`
- **Upstream `kcenon/*` lockfile provenance** (`runtime/adapters/kcenon.lock.json` pinned to upstream `main` commits):
  - `python3 -IB tools/kcenon_deps.py --verify-lock`
- **Bilingual documentation and Korean terminology compliance** ([spec/korean-terminology.json](spec/korean-terminology.json), [docs/korean-terminology.ko.md](docs/korean-terminology.ko.md)):
  - `python3 -IB tools/doccheck/check.py --syntax`
  - `python3 -IB tools/doccheck/terminology.py`
  - `python3 -IB tests/doc/test_doccheck.py -v`
- **GitHub Actions 40-hex SHA pin audit**:
  - `python3 -IB tools/audit_action_pins.py --check-sha`
- **Frozen AST interpreter & two-engine rule** ([docs/adr/adr-017-execution-engine-consolidation.md](docs/adr/adr-017-execution-engine-consolidation.md)):
  - Implement post-freeze language features in `typeck`, `mir_lower`, `mir_vm`, and `mir_llvm` only; register unsupported post-freeze constructs in the pre-execution `E_AST` freeze gate (`--engine ast` and pre-commit in `salus repl --engine ast`) instead of extending `engine_interpreter.cpp`.
  - Annotate tests for post-freeze features with `// engines: mir, native` and include **hand-derived expected output** (`// expect-stdout:`, `// expect-audit:`, or explicit hand-computed value assertions) because AST comparison does not run on them.
  - Record any `mir_lower.cpp` defect caught uniquely by AST comparison in ADR-017's defect ledger for `#593`.
- **Prototype compiler build and verification**:
  - `make -C compiler/prototype all`
  - `python3 -IB tools/verify.py`
  - `python3 -B tests/verify/test_verify.py -v`

## 5. Regulatory and External Review Integrity

- Never fabricate, self-approve, or close external human or expert review gates (`G3 item 4`, `G3b item 1`, `G4 items 1/3/4/7`, `#32`).
- Under **Decision #23** ([docs/08-roadmap.md](docs/08-roadmap.md#815-decision-log)), solo-project LLM-proxy audits (`review/g4-llm-proxy/*.json`, label `review:llm-proxy-verified`) may set `personal_milestone_ready: true` and close personal-project milestones (`#71`, `#73`), **provided** `independent_human_reviewers` stays `0`, `clinical_regulatory_ready` and `v1_release_ready` stay `false`, all human sign-off checkboxes (`[ ] Pass`, `[ ] Approved`, `[ ] G4 ①/③/④/⑦`) remain unchecked, and `#32` remains OPEN until independent human review completes.
- Keep prototype-scope engineering metrics clearly separated from clinical/regulatory medical-device readiness in [docs/guide/status.md](docs/guide/status.md), [spec/claims.md](spec/claims.md), and [docs/08-roadmap.md](docs/08-roadmap.md).
