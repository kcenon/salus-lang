# Comparison of AI-Authored Salus Iteration Code

> **Language**: **English** | [한국어](ai-authoring.ko.md)

Using the same Salus compiler and the same tasks, this study compares first drafts written with explicit `while` counters against `for … in` iteration. We observe whether code becomes shorter on the first attempt, whether units, integer boundaries, and job ordering are respected, and whether the model's actual output tokens also decrease. Learning time for C++ developers is a separate metric to be measured in a human-participant study.

## Pre-Registered Conditions (Set Before Invocation)

| Condition | Method |
|---|---|
| Tasks | Return the count of elements at or above a threshold among five latency samples. In the second task, submit a CPU job for each ID between two integers, elevate the priority of the last ID, and print results in submission order. |
| Count and order | Two tasks × two notations × two rounds, for eight invocations total. The notation order per task is reversed in the second round. For the same task, the instructions given to the model differ only in the final notation-specifying sentence. |
| Authoring conditions | Uses Opus in Claude Code, medium reasoning effort, and a single isolated turn. Each invocation receives the same language guide and the corresponding brief. The model uses no tools and cannot see other drafts or grading inputs. The entire text returned by the model is saved as the initial source. |
| Code and tokens | Measure UTF-8 bytes and line counts of `salus fmt` output before attaching the harness. Record CLI standard input, cache write, cache read, and output tokens, model ID, and elapsed call duration. Output tokens reported by the provider may reflect internal reasoning. |
| First-attempt judgment | Must pass type checking together with the fixed call site. Verify that the requested loop form was used, and compare AST, MIR, and native outputs against Python reference values. Apply two rejection tests with injected mass units to the latency task, and creation/collection ordering plus per-job priority tracking to the job task. |
| Comparison and review | Record pass/fail for all eight drafts. Paired comparisons of code size and output tokens use pairs where both notations passed the task. When a human provides a revised version, re-run the same tests and record added/deleted lines relative to formatter output. Until a reviewed version is received, revision volume remains unmeasured. |

Latency inputs include samples equal to the threshold, negative values, and decimals. Job inputs include an empty range, a single-element range, a range crossing from negative to positive, and `i32` minimum and maximum values. Fingerprints of the original code and prompts and per-call token counts are preserved. Experiment cost and duration may vary with model version, caching, and execution environment. [Exact prompts and inputs](../../review/ai-authoring/protocol.py) · [Opus collection tool](../../review/ai-authoring/collect.py)

The `protocol_sha256` recorded for the 16 archived drafts is the fingerprint of the entire pre-registered file including comments. The original text can be inspected via `git show eddf3b5:review/ai-authoring/protocol.py`. The replay tool registers a pair of SHA-256 digests for the original and the Korean-commented edition. Both editions have identical model instructions, inputs, and grading code. New collections record the fingerprint of the file used at runtime, and replay verifies the fingerprints of both the draft and the prompt individually.

## Second Condition Providing the Module Declaration

In the first experiment frozen at commit `eddf3b5`, all eight responses started directly with a function and emitted `E_SYNTAX` at line 1, column 1. The shared guide included the module name and function declaration examples, but omitted an example of the file's leading declaration. All eight initial drafts and their failure causes are preserved.

In the second condition, `Begin the source with this exact declaration on its own line: module study;` is prepended to every prompt. Changing only this sentence, eight new independent drafts are collected in the same order. Prior responses, diagnostics, and review results are not passed to the model. First-compile pass rates are reported separately for the two conditions, and paired comparisons between notations are performed within each condition.

## 2026-11-20 Technical Rehearsal Results

A total of 16 invocations were made with `claude-opus-5-5` in Claude Code 2.1.327. The condition providing the module declaration was frozen at commit `c82e14d`. Under this condition, all 8 drafts passed first type checking, the requested iteration notation and function boundaries, and behavioral checks across all three execution engines. In the latency task, both invalid unit cases were rejected. In the job task, per-ID priority and submission/collection order were verified, and native execution was cross-checked with 2 workers. All eight failed drafts from the first condition also passed the exact same checks once a single line `module study;` was prepended to a copy. That last figure is a reproduction result of an automated fix; actual senior revision volume and learning time remain unmeasured. [First-condition originals](../../review/ai-authoring/observed/original) · [Declaration-provided originals](../../review/ai-authoring/observed/module-line)

The table below shows the four pairs where both notations passed on the first attempt. Bytes cover the entire default-formatted module, tokens are per-call output recorded by the CLI, and time is elapsed wall-clock time from CLI process launch to response.

| Task · Round | `while` bytes | `for` bytes | `while` output tokens | `for` output tokens | `while` sec | `for` sec |
|---|---:|---:|---:|---:|---:|---:|
| Latency count 1 | 246 | 204 | 113 | 89 | 4.240 | 6.216 |
| Latency count 2 | 246 | 204 | 113 | 89 | 5.174 | 6.609 |
| Job submit 1 | 686 | 502 | 1,097 | 645 | 13.709 | 12.379 |
| Job submit 2 | 657 | 467 | 927 | 768 | 13.463 | 10.480 |
| Total | **1,835** | **1,377** | **2,250** | **1,591** | **36.586** | **35.684** |

Across the two tasks, writing `for` directly over arrays or ranges produced source shorter by 458 bytes (25.0%) and output shorter by 659 tokens (29.3%) than manual counters. In latency counting, the `for` invocation took longer in both rounds. These observations come from one model and two fixed tasks. Notation selection uses code size and behavioral checks; invocation duration and senior review time are measured separately.

## Re-Running or Reviewing Revised Drafts

From the repository root, run the commands below with Python 3.9+ and `clang++`. Re-grading reads stored drafts and invocation logs, so no API calls are made. The default command prints all passes and failures for both conditions, and `--json` outputs per-engine verdicts, code/token deltas, and SHA-256 digests of the compiler and runtime used.

```sh
make -C compiler/prototype
python3 -IB review/ai-authoring/replay.py
python3 -IB review/ai-authoring/replay.py review/ai-authoring/observed/module-line --require-pass
```

To measure revision volume, copy the original and name the file after the test ID. For example, edit and save `jobs-for-1.sal` between the commands below. `--reviewed` preserves the first-draft verdict while re-grading the revised version. Items without a revised version remain `pending`. Added and deleted line counts are recorded relative to formatter output when both versions are formattable, or relative to raw text if there is a syntax error. After completing the full run, the default exit code is 0. Under `--require-pass`, the exit code is 1 if any submitted revision or any unrevised original draft fails, and 2 if required files or tools are missing.

```sh
sample=review/ai-authoring/observed/module-line
review_dir=$(mktemp -d)
cp "$sample/jobs-for-1/draft.sal" "$review_dir/jobs-for-1.sal"
code --wait "$review_dir/jobs-for-1.sal"
python3 -IB review/ai-authoring/replay.py "$sample" --reviewed "$review_dir" --require-pass --json
```

To collect new model responses, specify a separate path in an environment with Claude Code access. Re-running with the same path verifies fingerprints and reuses completed calls. The command below invokes Opus up to eight times under the module-declaration condition. [Replay tool](../../review/ai-authoring/replay.py) · [Validator regression tests](../../tests/prototype/test_ai_authoring.py)

```sh
run_dir=$(mktemp -d)
python3 -IB review/ai-authoring/collect.py "$run_dir" --brief module-line
python3 -IB review/ai-authoring/replay.py "$run_dir" --json
```

## Re-Reviewing Preserved Drafts in the Editor

The host test of extension 0.33.0 opens each of the eight `draft.sal` files from the initial condition in a new editor buffer. It executes the actual **Add module declaration** action, replaces the selected name with `study`, and grades the eight separate copies via `replay.py --reviewed … --require-pass`. All passed across all three engines and task-specific checks. The raw first-attempt pass rate remains 0/8, while the second condition that received an explicit module example is 8/8. Senior revision time remains a separate human-measured metric. [Editor regression tests](../../editors/vscode/test/editor.cjs) · [Original drafts](../../review/ai-authoring/observed/original)
