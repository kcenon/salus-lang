# salus-lang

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

## Branching and Merge Policy

Canonical rules live in [AGENTS.md](AGENTS.md) and [CONTRIBUTING.md](CONTRIBUTING.md):

- **Protected branches (`develop`, `main`)**: Never direct-push or force-push; always open a PR and require all CI checks to pass before merging.
- **Topic PRs -> `develop`**: **Squash merge ONLY** (`gh pr merge <pr> --squash --delete-branch`) so `develop` keeps one commit per PR.
- **Milestone promotion PRs (`develop` -> `main`)**: **Regular merge commit ONLY** (`gh pr merge <pr> --merge`; NEVER `--squash`, NEVER `--rebase`, NEVER `--delete-branch`).
  - Use sequential milestone subjects continuing after `M13` (`7160158`):
    `milestone(MXX): <Official Phase/Gate/Decision Name> - <Key Deliverable>`
  - This preserves `merge-base(main, develop) == develop` and keeps `git log --first-parent main` clean without branch divergence.

- **macOS PR checks** use [local macOS verification](CONTRIBUTING.md#local-macos-verification) for same-repository PRs into `develop` and `develop -> main`. Verify the new promotion candidate after updating `develop`.

## Key Project Constraints

- **Pure 7-bit ASCII English & no AI attribution**: All git commits, PR titles/bodies, and GitHub issue titles/comments must be 7-bit ASCII English with zero AI attribution or `Co-Authored-By` trailers.
- **Two-engine rule & hand-derived expected output ([ADR-017](docs/adr/adr-017-execution-engine-consolidation.md))**: New language features after `#611` are implemented only in `typeck`, `mir_lower`, `mir_vm`, and `mir_llvm`, rejected pre-execution with `E_AST` in `--engine ast` and pre-commit in `salus repl --engine ast`, and tested with `// engines: mir, native` plus hand-derived expected output. Record any lowering defect caught uniquely by AST comparison in ADR-017 §4.3.
- **Zero-Python runtime core**: Compiler and runtime binaries in `compiler/prototype/`, `runtime/`, and `stdlib/` must never depend on Python at runtime (`tools/check_boundary.py`).
- **Upstream `kcenon` pinning**: `runtime/adapters/kcenon.lock.json` tracks upstream `kcenon/*` `main` commits (`--verify-lock`).
- **Regulatory separation**: Prototype verification is synthetic-data only; never self-approve or falsify external review gates in [docs/guide/status.md](docs/guide/status.md) or [docs/08-roadmap.md](docs/08-roadmap.md). Under **Decision #23**, solo-project LLM-proxy audits (`review/g4-llm-proxy/*.json`, label `review:llm-proxy-verified`) may close personal-project milestones (`#71`, `#73`) with `personal_milestone_ready: true`, while `independent_human_reviewers` stays `0`, `clinical_regulatory_ready` and `v1_release_ready` stay `false`, and `#32` plus all human sign-off checkboxes remain open/unchecked.
