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

## Commit, PR, and Issue Guidelines

- Follow Conventional Commits for topic PRs into `develop` (`feat(...)`, `fix(...)`, `docs(...)`, `refactor(...)`, `test(...)`, `ci(...)`, `chore(...)`).
- Use **pure 7-bit ASCII English** for all commit messages, PR titles/bodies, and GitHub issue comments.
- Do not include AI attribution or `Co-Authored-By` trailers in commits, PRs, or issues.
- If modifying `.ko.md` or `.ko.svg` documentation, follow [docs/korean-terminology.ko.md](docs/korean-terminology.ko.md) and [spec/korean-terminology.json](spec/korean-terminology.json).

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
