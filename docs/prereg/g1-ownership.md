# Formal G1 Ownership Task Candidates

> **Language**: **English** | [한국어](g1-ownership.ko.md)

A4 and B4 are formal G1 review drafts authored by AI and verified against the actual compilers. Zero live participants have performed these candidates. By the 2026-12-06 decision, participant experiments are not a condition for G1 ([Decision Record #19](../08-roadmap.md#815-decision-log)). The [reviewer case file](../../review/g1-ownership/candidates.json) holds starter code, reference solutions, plausible-but-wrong fixes, public/private entry points, and expected outputs for both languages. These are not included in the existing 6 pilot tasks or participant assignments. Participants receive only the starter code and public task; the reviewer file containing reference solutions and private grading inputs is not distributed.

| Candidate | Defect and Task | Wrong Fix Passing Public Input and Private Discrimination |
|---|---|---|
| A4 Specimen Queue | Moves the specimen as an argument to `enqueue`, then reads a number from the old `pending`. Print the registered specimen's label and actual assigned lane number after the registration call's event. | Prints the requested number instead of the assigned number. In the public input both numbers are 2. Private inputs cross-check 2→5, 4→1, and 3→3. |
| B4 Device Telemetry Route | Passes `selected` into `start`, which returns nothing, then reads the port field again. Print the route name first, followed by the port number of the actually selected route. | Saves the primary port before consumption and always prints it. The public input selects the primary route. Private inputs cross-check backup, primary, and backup routes with distinct port numbers. |

A4's reference solution reads the field from the new owner returned by the function. Because B4 does not return the owner, it reads only the `Copy` `i32` port of the selected route before consumption while preserving output order. Both tasks use nominal structs in Salus and structs with a `String` field in Rust; the reference solutions do not add cloning. A4 involves a return value and a registration event, while B4 involves route-selection branching and pre/post-consumption execution order; diagnostic clues and revision effort would be assessed in human pre-testing.

Verified on macOS arm64 using Salus at source revision `28d97df` and `rustc 1.90.0`. Across both public and private cases, the starter code produced the same move errors and the reference solutions passed both stages. All wrong fixes compiled and ran cleanly, matching public outputs and diverging on private outputs.

| Candidate | Salus Starter Diagnostic | Rust Starter Diagnostic |
|---|---|---|
| A4 | 14:17 `E_MOVE`, use of moved value 'pending' | 15:20 `E0382`, borrow of moved value: `pending` |
| B4 | 14:17 `E_MOVE`, use of moved value 'selected' | 15:20 `E0382`, borrow of moved value: `selected` |

Run from the repository root with Python 3.9+, a C++20 build toolchain, Cargo, and `rustc` available. The checker invokes the actual compilers via the existing evaluator and compares stdout (down to trailing newlines) against expected outputs with empty stderr. It creates no participant sessions or logs. Output comparison checks `enqueue`'s registration event and `start`'s output order; acceptability of edits that bypass the call to produce the same output is handled during human review. [Reviewer checker](../../review/g1-ownership/check.py)

```sh
python3 -IB review/g1-ownership/check.py
```

`kcenon` will prepare the two formal sets and verify the idiomaticity of the starter code and Rust solutions, task difficulty, diagnostic clues, assignment order, and single-author bias via a separate Sol pre-review and a live participant pilot. Task suitability judgment and adoption decision have not yet been recorded. [G0 Decision Record](g0-review.md#adopted-preregistration-policies-and-subsequent-freezes) · [G1 Pre-Registration Rules](../08-roadmap.md#88-alternative-review-must-it-be-a-new-language)
