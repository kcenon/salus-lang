"""Collect eight independent, one-turn Opus drafts. Replay uses no model calls."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from protocol import SYSTEM, plan


FLAGS = ["-p", "--model", "opus", "--effort", "medium", "--output-format", "json",
         "--no-session-persistence", "--tools", "", "--strict-mcp-config",
         "--setting-sources", "", "--disable-slash-commands", "--max-turns", "1"]
BRIEF_VERSIONS = ("original", "module-line")


def digest(data):
    return hashlib.sha256(data).hexdigest()


def instructions(trial, brief):
    prompt = trial.prompt()
    if brief == "module-line":
        prompt = "Begin the source with this exact declaration on its own line: module study;\n" + prompt
    return FLAGS + ["--system-prompt", SYSTEM, "--", prompt]


def fingerprint(trial, brief):
    return digest(json.dumps(instructions(trial, brief), ensure_ascii=False).encode())


def read_trial(root, trial, expected_brief=None):
    folder = root / trial.name
    source = (folder / "draft.sal").read_bytes()
    call = json.loads((folder / "call.json").read_text(encoding="utf-8"))
    if not isinstance(call, dict):
        raise ValueError(f"{trial.name}: invalid call record")
    brief = call.get("brief", "original")  # The first preregistered sample predates the second condition.
    if (call["trial"] != trial.name or call["source_sha256"] != digest(source)
            or brief not in BRIEF_VERSIONS or (expected_brief and expected_brief != brief)
            or call["prompt_sha256"] != fingerprint(trial, brief)
            or call["protocol_sha256"] != digest((HERE / "protocol.py").read_bytes())):
        raise ValueError(f"{trial.name}: source or protocol fingerprint mismatch")
    if not call["model"].startswith("claude-opus-") or call["turns"] != 1:
        raise ValueError(f"{trial.name}: expected one Opus turn")
    tokens = call["tokens"]
    if not isinstance(tokens, dict) or any(type(tokens.get(k)) is not int or tokens[k] < 0 for k in
            ("inputTokens", "cacheCreationInputTokens", "cacheReadInputTokens", "outputTokens")):
        raise ValueError(f"{trial.name}: incomplete token accounting")
    return source.decode(), call


def generate(cli, version, trial, root, brief):
    # The author gets only the common reference, the brief and the requested
    # style. No tool, prior draft, hidden driver or grading result is supplied.
    with tempfile.TemporaryDirectory(prefix="salus-author-") as empty:
        start = time.monotonic_ns()
        proc = subprocess.run([cli, *instructions(trial, brief)], cwd=empty, stdin=subprocess.DEVNULL,
                              capture_output=True, text=True, timeout=300)
        elapsed = (time.monotonic_ns() - start) // 1_000_000
    if proc.returncode:
        raise ValueError(f"{trial.name}: Claude exited {proc.returncode}: {(proc.stderr or proc.stdout)[-600:]}")
    result = json.loads(proc.stdout)
    if result["is_error"] or result["num_turns"] != 1 or len(result["modelUsage"]) != 1:
        raise ValueError(f"{trial.name}: expected one complete model response ({result.get('subtype')})")
    model, usage = next(iter(result["modelUsage"].items()))
    if not model.startswith("claude-opus-"):
        raise ValueError(f"{trial.name}: unexpected model {model}")
    source = result["result"].encode()
    tokens = {key: usage[key] for key in ("inputTokens", "cacheCreationInputTokens",
                                          "cacheReadInputTokens", "outputTokens")}
    if "thinkingTokens" in usage:
        tokens["thinkingTokens"] = usage["thinkingTokens"]
    call = dict(trial=trial.name, brief=brief, model=model, cli=version, turns=result["num_turns"],
                elapsed_ms=elapsed, duration_ms=result["duration_ms"], tokens=tokens,
                usage_cost_usd=usage.get("costUSD"), cost_basis=usage.get("costBasis"),
                prompt_sha256=fingerprint(trial, brief), protocol_sha256=digest((HERE / "protocol.py").read_bytes()),
                source_sha256=digest(source))
    # Publish the original reply and its accounting together. A retry leaves
    # each completed first draft intact, even if its program fails to compile.
    with tempfile.TemporaryDirectory(dir=root) as tmp:
        folder = Path(tmp)
        (folder / "draft.sal").write_bytes(source)
        (folder / "call.json").write_text(json.dumps(call, indent=2) + "\n", encoding="utf-8")
        folder.rename(root / trial.name)


def collect(root, command, brief):
    root.mkdir(parents=True, exist_ok=True)
    fd = os.open(root, os.O_RDONLY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        pending = []
        for trial in plan():
            if (root / trial.name).exists():
                read_trial(root, trial, brief)
            else:
                pending.append(trial)
        if not pending:
            return
        cli = shutil.which(command)
        if not cli:
            raise ValueError(f"Claude CLI not found: {command}")
        cli = os.path.abspath(cli)  # Keep the name used by CLI shims.
        version = subprocess.check_output([cli, "--version"], text=True, timeout=15).strip()
        for trial in pending:
            print(f"Collecting {trial.name}", file=sys.stderr, flush=True)
            generate(cli, version, trial, root, brief)
    finally:
        os.close(fd)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--claude", default="claude")
    parser.add_argument("--brief", choices=BRIEF_VERSIONS, default="original")
    args = parser.parse_args()
    try:
        collect(args.directory.resolve(), args.claude, args.brief)
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as exc:
        parser.exit(2, f"collection failed: {exc}\n")


if __name__ == "__main__":
    main()
