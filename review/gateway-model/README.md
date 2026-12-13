# Pre-Check Model of Radiology Gateway Transition Rules

> **Language**: **English** | [한국어](README.ko.md)

A small Python model written by the author translating the rules of [docs/05](../../docs/05-network-hl7.md) §5.8 and the [transition table](../../spec/gateway-transitions.md). Background and results are recorded in [09](../../docs/09-conservative-review.md) §9.14–§9.17.

- **Nature**: Author's pre-check. It is not a formal test, nor does it close findings or promote entries in the claims ledger (08 §8.3.3, §8.6). Before P3b, the model will be rebuilt from 05 §5.8 without copying M4 implementation behavior and will undergo a separate Sol pre-review (08 §8.6). This model serves as a reference artifact for comparison at that time.
- **Archival history**: Initially placed in a temporary session working directory, which was wiped once. It was reconstructed by combining the original and edits preserved in the working conversation. On 2026-11-17, when placing the repository under version control, it was moved into this directory.
- **Verification of the reconstructed model**: The reconstructed model reproduced all four pre-deletion results (state counts and violation paths). This is only a regression check; it is not a proof that the reconstructed model is identical to the original in its entirety (§9.15). Having the same state count for the same scope does not prove model equivalence either.
- **Defect in the §9.14 edition**: Found by the third external review. Because it only checked whether a primary archive record "existed," it missed states where the recorded content (patient) differed from the actual archive. The "no violations" results in §9.14 were produced under that check. Fixes are in §9.15.
- **Defect in the §9.15 edition**: Found by the fourth external review. The model had no case where content never sent by the gateway existed in the primary archive, and P-7 passed as long as "anything" existed in the primary archive. It therefore missed a path that deleted the original because of a different object sharing the same UID. Fixes are in §9.16.
- **Defect in the §9.16 edition**: Found by the fifth external review. A query that confirmed unknown content did not classify the job, and discard accepted only archive-blocked jobs and a subset of withdrawn jobs. No property checked for finished jobs whose originals remained with no way to discard them, since keeping the original is on the safe side under P-7. Fixes and new properties (P-9, P-10) are in §9.17. Because the model has only a single order, the orderless-release finding from the same review was not checked with the model.

| File | Contents |
|---|---|
| `gwmodel.py` | The model. `python3 -I gwmodel.py old\|new [options]`. Performs property checks (P-1–P-5, deadlock states of P-6, P-7–P-10). With `--foreign=N`, another system writes an object with the same UID into the primary archive up to N times |
| `replay.py` | Follows a sequence of transition names and checks the same properties as the explorer. Appending `'(막힘)'` or `'(폐기할 수 없음)'` at the end of a path also checks for that violation in the final state. Violations are reported even without a marker |
| `run-9.17.sh`, `run-9.17/` | Scopes and mutations run in §9.17, raw outputs, and SHA-256 recorded before execution |
| `attrib-9.17/` | Attribution of state-count differences between §9.17 and §9.16 by cause, reverting this section's fixes in groups. Output of `tools-9.17/attrib.py`; used for analysis, so P-9 violations are not pruned |
| `find-9.17/` | Shortest paths found with the pre-fix §9.17 model (commit `3571b15`). Output of `tools-9.17/find.py` |
| `run-9.16.sh`, `run-9.16/` | Scopes and mutations run in §9.16, raw outputs, and SHA-256 recorded before execution |
| `run-9.16-pre/` | First run of §9.16, executed with the model before fixing A-9 (commit `aa546dd`); produced a deadlock in the scope combining foreign writes and the dead-letter queue |
| `run-9.15.sh`, `run-9.15/` | Scopes and mutations run in §9.15, raw outputs, and SHA-256 recorded before execution |
| `run-9.15-pre/` | First run of §9.15, executed with the model before fixing A-5 (commit `307f8f6`); produced a deadlock in the human correction 2 scope |
| `runall4.sh`, `runall_p8.sh`, `run-9.14/` | Runs and raw outputs of §9.14 (the edition with the missing check). `gwmodel_p8.py`, called by `runall_p8.sh`, was deleted when P-8 was merged into `gwmodel.py`; it remains in the initial commit |
| `tools-9.14/`–`tools-9.17/` | Table generation, document editing, and self-check scripts used when writing each section. `tools-9.17/find.py` finds the shortest path to the first state satisfying a condition without modifying the model. Two shell scripts in `tools-9.14/` originally contained absolute paths from the authoring machine and were updated on 2026-11-29 to use script-relative paths and the `SP` environment variable |

The §9.14 edition of the model is in the initial commit (`0a49604`). Subsequent revisions can be viewed in Git history and §9.15–§9.17.

Running `python3 -I -m unittest discover -s review/gateway-model` from the repository root verifies the P-2 judgment for foreign objects and replays all 27 violation paths saved in §9.17. The commit reproducing the file hashes at the time of §9.17 and the document including the follow-up verification is `a930706`.

Even comment edits change a source file's SHA-256. Use the files at the baseline commit above for historical hash comparisons, and verify current model behavior by replaying the 27 saved paths.

`salus verify` in the subsequent prototype runs the Salus tests specified by `.salproj`. When reviewing this model's state transitions and the §9.17 violation paths, compare the replay command output above against the original raw outputs. [Scope of execution basis in the transition table](../../spec/gateway-transitions.md#scope-of-executable-evidence)
