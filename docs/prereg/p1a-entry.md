# P1a Entry Judgment

> **Language**: **English** | [한국어](p1a-entry.ko.md)

On 2026-11-24, under an automated judgment delegated by `kcenon`, we first freeze the minimal UI diagnostic set and then **approve entry into P1a.** We reviewed the P0 completion revision `3c3e3046ca6053e00d0406f1315c3a2f949939eb` on local `main` together with the prior-work review and model-combination tests in this change. A separate Sol pre-review verified the model scope, source texts, and diagnostics to be frozen. The approval scope is P1a entry under §8.3.1. [P0 Completion Judgment](p0-completion.md) · [P1a Scope](../08-roadmap.md#85-core-challenge-of-p1a-the-borrow-checker)

| Pre-Entry Verification Item | Judgment and Execution Evidence |
|---|---|
| P0 completion | Delegated first-pass hazard review, EBNF freeze, and P0 completion were recorded at `3c3e304`. [P0 sequence and hashes](p0-completion.md) |
| §8.5 specified model and counterexamples | Cross-checked MVP owned capture and immediate await, gateway local borrows, viewer callbacks and interior mutability, parent drop/leak under parallel borrows, and external mutation / dynamic sink cases of `Phi::map`. Model regressions 20/20, initial ownership/argument combinations 32, additional local-borrow/await/drop combinations 48, and purity call candidates 32 all passed. Verdicts and observations on all 5/5 common cases supported by the actual prototype also matched. [Model and reproduction](../../review/p1a-semantics/README.md) |
| Prior work per decision and UCUM | Cross-checked ownership/borrowing, async frames, local/parallel tasks, drop/cancellation, and `Phi::map` effect restrictions in docs 02 and 03 against designated references. Verified UCUM per §8.11 against the frozen 2.2 source used by M1. [Semantic decision rationale](../../review/p1a-semantics/prior-work.md) · [UCUM source and Salus choices](m1-unit-oracle.md#pre-p1a-ucum-source-cross-check) |
| Minimal diagnostic set | Re-verified the four violations (units, coordinate spaces, PHI, ownership) and their corrected examples with actual `salus check`. Diagnostic IDs, start locations, and stderr for all four rejections, as well as clean passes for all four fixes, all matched. The manifest and catalog source below are frozen as the P1a baseline. [Tests and fix examples](../../tests/ui/README.md) |

The frozen revision of `tests/ui/p1a-baseline.json` and the catalog source is `ab6d94834abebaf11eb3e78dcdc78a9df151aef9`. The two files at execution time are pinned to the following SHA-256 digests:

| File | SHA-256 |
|---|---|
| `tests/ui/p1a-baseline.json` | `bc265908d82ee29052ffd058882a3bef1c3ceb938d5a3beb1514d0fc0333242d` |
| `tests/prototype/test_diagnostics_catalog.py` | `71c5635051bbb80529a4bc77163e33abd0b7bc76809e69b6abea52ad3148335e` |

The manifest freezes both the exact source bytes and expected stderr for each of the four selected cases. Corrected examples and the manifest may be updated to a new revision with documented rationale per §8.3.3. The current check start positions and diagnostic strings serve as a minimum baseline and are not expanded into expected values for out-of-scope tests.

The renderer-free viewer source passed design-syntax parsing. `E_SYNTAX` remains at 4:20 on `&Cell<i32>` in the baseline prototype. Actual unannotated type checking per §8.5 and common-input cross-checking of the new borrow, capture, and purity rules begin **in P1a**. P1a exit will verify the frozen UI set, documentation type-checking results for supported phases, and the second-pass hazard analysis. Within this entry scope, there are 0 unresolved critical/high items and 0 waivers. This approval does not include G1 triggering/passage, P1a implementation/completion, live participant/product evaluation, or separate human judgment. [Current prototype boundary](../../review/p1a-semantics/README.md) · [Subsequent gates](../08-roadmap.md#833-gates)

## Reproduction

```sh
python3 -IB -m unittest discover -s review/p1a-semantics
python3 -IB review/p1a-semantics/compare.py --salus compiler/prototype/build/salus
python3 -IB tests/prototype/test_diagnostics_catalog.py DiagnosticsCatalog.test_p1a_ui_baseline
```

You can extract the frozen-revision files separately, verify the two SHA-256 digests above, and reproduce the same four rejections and four fixes with the current compiler. The current catalog also checks new representative MIR cases.

```sh
(
    set -e
    freeze_dir=$(mktemp -d)
    trap 'rm -r "$freeze_dir"' EXIT
    git archive ab6d94834abebaf11eb3e78dcdc78a9df151aef9 \
        tests/ui/p1a-baseline.json tests/prototype/test_diagnostics_catalog.py |
        tar -x -C "$freeze_dir"
    shasum -a 256 "$freeze_dir/tests/ui/p1a-baseline.json" \
        "$freeze_dir/tests/prototype/test_diagnostics_catalog.py"
    python3 -IB "$freeze_dir/tests/prototype/test_diagnostics_catalog.py" \
        "$PWD/compiler/prototype/build/salus" DiagnosticsCatalog.test_p1a_ui_baseline
)
```
