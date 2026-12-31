# Contributing to Salus

Thank you for contributing to `kcenon/salus-lang`. Salus is currently an experimental language specification and multi-engine prototype intended for synthetic-data testing and evaluation only (not for clinical or patient-data deployment; see [docs/guide/status.md](docs/guide/status.md)).

## Prerequisites

- C++20 compiler (`clang++` or `g++`) and GNU Make or CMake + Ninja
- LLVM / Clang toolchain on `PATH` for native AOT builds (`salus build`, `salus emit-llvm`)
- Python 3 (for doccheck, boundary, lockfile, and regression suites)
- Node.js / npm (for `editors/vscode/` extension tests)
- GitHub CLI (`gh`) for PR creation and CI verification

## Development Workflow and Branching Model

1. **Always branch from `develop`** (never push directly to `develop` or `main`):

   ```bash
   git checkout develop
   git pull --ff-only origin develop
   git checkout -b feat/your-topic
   ```

2. **Target `develop` for all work PRs**:
   - Open PRs against `base: develop`.
   - Wait until every check in `gh pr checks` succeeds.
   - Merge into `develop` using **squash merge ONLY** (`gh pr merge <pr> --squash --delete-branch`), keeping one commit per PR on `develop`.

3. **Promote milestones from `develop` to `main` with regular merge commits**:
   - Maintainers promote verified milestones from `develop` to `main` via a `develop -> main` PR using a **regular 2-parent merge commit ONLY** (`gh pr merge <pr> --merge` without `--squash` or `--delete-branch`).
   - Promotion merge commit subject format (sequentially after `M13` at `7160158`):

     ```text
     milestone(MXX): <Official Phase/Gate/Decision Name> - <Key Deliverable>

     Milestone: MXX - <Name>
     Phase / Gate: <Official Track L / Gate Status>
     Source develop commit: <short-sha>
     Included commits: <count> (<prev-short>..<short-sha>)

     Key deliverables:
     - <deliverable>
     ```

   - Never squash-merge `develop` into `main`; doing so breaks the shared commit ancestor (`merge-base`) and turns `git log --first-parent main` into disconnected history snapshots.

## Local macOS verification

For a ready in-repository PR to `develop` or a `develop -> main` promotion, the owner reviews the merge commit and runs the following from the separately installed, trusted Mac controller. Never run a controller supplied by the PR. Forks cannot start local runners.

```bash
./salus-ci plan --pr <number>
./salus-ci run --pr <number> --merge-sha <reviewed-merge-sha> --cpu 3 --publish
./salus-ci verify-cleanup
```

The private runner executes regression and live-link steps from `scripts/ci/macos-arm64.yml` and Darwin packaging checks from `release-multiplatform.yml`. Review changes to either file and update the private driver's pins before testing. Each suite uses a fresh VM. The controller checks the workflow logs, commit and both parents, runner identity and VM removal before it reports success on the PR head.

The Linux job checks the latest owner-issued `salus/macos-isolated` result against the PR number and full merge SHA. It waits up to 10 minutes for the Mac to start and up to 150 minutes total for a result. If it times out, complete the local run and re-run the verifier. Test again when either parent changes, including any open promotion after a merge into `develop`. Only `v*` tag pushes use a hosted Mac for release signing and publication.

## Commit, PR, and Issue Guidelines

- Follow Conventional Commits for topic PRs into `develop` (`feat(...)`, `fix(...)`, `docs(...)`, `refactor(...)`, `test(...)`, `ci(...)`, `chore(...)`).
- Use **pure 7-bit ASCII English** for all commit messages, PR titles/bodies, and GitHub issue comments.
- Do not include AI attribution or `Co-Authored-By` trailers in commits, PRs, or issues.
- If modifying `.ko.md` or `.ko.svg` documentation, follow [docs/korean-terminology.ko.md](docs/korean-terminology.ko.md) and [spec/korean-terminology.json](spec/korean-terminology.json).

## Execution Engine Freeze & New-Feature Testing Policy ([ADR-017](docs/adr/adr-017-execution-engine-consolidation.md))

The AST reference interpreter (`compiler/prototype/typeck/engine_interpreter.cpp`) is **frozen** at its bounded comparison feature set with no scheduled removal:

- **Two-engine implementation rule**: Implement new language features only in `typeck`, `mir_lower`, `mir_vm`, and `mir_llvm`. Do not extend `engine_interpreter.cpp` with new language semantics; instead register post-freeze constructs in the pre-execution `E_AST` gate (`check_ast_program_supported` / `check_ast_repl_cell_supported`) so `--engine ast` rejects them before any program output and `salus repl --engine ast` rejects them before committing the cell.
- **Expected-output requirement**: Tests for post-freeze features must declare `// engines: mir, native` and **must include hand-derived expected output** (`// expect-stdout:`, `// expect-audit:`, or explicit hand-computed value assertions) because they are no longer cross-checked against the AST interpreter.
- **Three-engine comparison on the frozen subset**: Keep `--engines=both` and `salus verify` passing across all three engines (`ast`, `mir`, `native`) for existing frozen-subset features.
- **Lowering defect ledger**: Whenever AST-vs-MIR comparison catches a `mir_lower.cpp` defect that passed `typeck`, `mir::verify`, and MIR-vs-native comparison, record it in [ADR-017 §4.3](docs/adr/adr-017-execution-engine-consolidation.md#43-ast-only-lowering-defect-ledger-evidence-for-593) as evidence for `#593`.

## Local Verification Checklist

```bash
make -C compiler/prototype all
python3 -IB tools/verify.py
python3 -IB tools/check_boundary.py
python3 -IB tools/kcenon_deps.py --verify-lock
python3 -IB tools/doccheck/check.py --syntax
python3 -IB tools/doccheck/terminology.py
python3 -IB tests/doc/test_doccheck.py -v
python3 -IB tools/audit_action_pins.py --check-sha
```

## License and DCO

- This repository is licensed under the **Apache License 2.0 with LLVM Exception** (`Apache-2.0 WITH LLVM-exception`); see [LICENSE](LICENSE) and [NOTICE](NOTICE).
- Contributions are submitted under the terms of Apache License 2.0 Section 5 unless explicitly stated otherwise.
- Every commit must include a Developer Certificate of Origin (DCO) sign-off trailer (`git commit -s`):
  `Signed-off-by: Your Name <you@example.com>`.

## References

- [AGENTS.md](AGENTS.md) -- Authoritative project and merge rules
- [CLAUDE.md](CLAUDE.md) -- Repository overview and constraints
- [README.md](README.md) -- Project introduction and architecture tour
- [docs/08-roadmap.md](docs/08-roadmap.md) -- Track L/M phases and gate criteria
- [SECURITY.md](SECURITY.md) -- Security support policy and Coordinated Vulnerability Disclosure
- [LICENSE](LICENSE) -- Apache-2.0 WITH LLVM-exception license text
- [NOTICE](NOTICE) -- Copyright and attribution notices
- [TRADEMARKS.md](TRADEMARKS.md) -- Trademark and certification mark guidelines
- [docs/safety-manual.md](docs/safety-manual.md) -- Safety qualification manual
