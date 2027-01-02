# Claim Test Cases

> **Language**: **English** | [한국어](README.ko.md)

This suite tests guarantees from the [Claim Registry](../../spec/claims.md) against the prototype using rejection and acceptance cases. The suite must pass before a claim's status in the registry can be marked as "tested". Judgments, scope, and cross-review results are recorded in [Claims Tested in P1a](../../docs/prereg/claims-p1a-tested.md).

```sh
make -C compiler/prototype
python3 -IB tests/claims/test_claims.py
python3 -IB tests/claims/test_claims_harness.py
```

## Criteria for Adding Cases

**Case count is not evidence.** Every case must have a "defect that would be missed without this case", documented on its `// rule:` line. If you cannot write one, do not add the case.

- Do not repeat the same check path with mere syntactic variations.
- Choose boundaries where rules diverge. For example, for potentially lossy conversions, a case where **the current value fits but must still be rejected because of the type pair** discriminates the check better than a large out-of-range value.
- Turn hazard scenarios cited in the design documents directly into test cases.
- Ensure there is only a single reason for rejection. A source file rejected by another rule cannot serve as evidence for the target claim.
- Acceptance cases act as controls that catch "checks that reject everything". Compare values inside the program and print `true`/`false`, integers, or fixed strings so assertions do not depend on formatting.

## Case Structure

Each `.sal` file directly under a `CL-NN/` directory is a single test case. Cases requiring multiple modules are placed in a subdirectory containing `main.sal` and the module files.

| Comment | Meaning |
|---|---|
| `// claim: CL-NN` | The claim under test; must match the directory name |
| `// rule: sentence` | The rule from which the expected outcome is derived and the defect this case catches; required in every case |
| `// reject: E_code` | Exactly this single static diagnostic must be emitted on this line; used exactly once in a rejection case |
| `// out: string` | One line of standard output for an acceptance case; order of comments matches output order |
| `// audit: string` | One line of audit output (`audit:` lines on stderr); if any is present, all audit lines are matched |
| `// fails: E_code` | Passes static checking but halts at runtime on this line with this diagnostic; `out` lines are output produced before halting |
| `// release` | Also builds and runs the native binary under `--release` for acceptance and runtime-failure cases |
| `// engines: mir, native` | Runs acceptance cases on MIR and native (asserting the frozen AST interpreter rejects with `E_AST`) |
| `// engines: native` | Runs `salus check` and native execution only, for FFI-backed stdlib acceptance cases calling C99 runtime shims |

- For rejection cases, `check`, `run` on AST and MIR, and `build` must all emit only the static diagnostic specified by the marker. Failing after an executor has entered the program does not count as a static rejection.
- For acceptance cases, `check` must pass silently, and standard output from AST, MIR, and native execution must match the `out` lines.
- `REQUIRED` specifies the case kinds required for each claim. The three kinds are static rejection (`reject`), runtime failure (`fails`), and acceptance (neither `reject` nor `fails`). The default is rejection and acceptance.
- Add `fails` for claims that also assert or rely on runtime failure. CL-35 (rejection of side-effecting contract expressions and panic on false contracts) and CL-62 (distinction between static rejection and runtime errors) require all three. CL-70, whose negative cases are runtime panics only, requires `fails` and acceptance instead of static rejection.

## Claim Lists and Case Kinds

`test_claims.py` divides claims into three lists and declares per-claim case-kind requirements separately. Every claim marked "tested" or "evidenced" in the registry must appear in exactly one of `PROMOTED` and `EXTERNAL`, and must not appear in `OBSERVED`; otherwise the suite fails.

| Name | Meaning |
|---|---|
| `PROMOTED` | Claims marked as "tested" or "evidenced" in the registry that have cases in this suite |
| `OBSERVED` | Claims whose cases pass but have not been promoted. Currently empty. CL-08 was here until a counterexample where a bound but unused `Result` slipped through was fixed in the implementation, after which it moved to `PROMOTED`. CL-11 (coordinate frames), CL-35 (contracts), and CL-70 (panics on indexing and division by zero) were held here because their test phases extended beyond P1a; on 2026-11-30, the owner directed proceeding per review guidance, updating the judgment criteria to promote them to scoped "tested" status and moving them to `PROMOTED`. They were promoted without a narrow re-verification and independently re-verified in a separate session before committing the same day (all 22 mutations failed on their respective cases with no blocking findings) |
| `EXTERNAL` | Claims marked as "tested" or "evidenced" in the registry that have no cases here and are verified by other test files. Each claim's `evidence.json` must list at least one test in `verification_tests`, every listed path must be an existing file, and at least one must be a test file (`test_*.py` under `tests/`) outside `tests/claims/`. The registry and this suite's own files do not test the claim, so they are not sufficient on their own |
| `REQUIRED` | Required case kinds for each claim in `PROMOTED` or `OBSERVED` (see the last two bullets of "Case Structure" above) |

## Adding New Cases

1. Derive expected outcomes from the claim statement and design document rules. Do not copy diagnostics or outputs produced by running the prototype.
2. Write the case and expected outcomes first, then run it. If they disagree, determine whether the rule or the implementation is wrong before adjusting expectations, and file any implementation discrepancy in the [Anomaly List](../../docs/anomalies.md).
3. When promoting a new claim, add its ID to `PROMOTED` (or to `EXTERNAL` if other test files verify it without cases here) and update the registry status and record document in the same commit. If it requires case kinds other than the default (rejection and acceptance), also record it in `REQUIRED`.
