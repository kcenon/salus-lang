"""독립적인 한 턴짜리 Opus 초안 여덟 개를 수집한다. 재실행은 모델 호출을 쓰지 않는다."""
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
# 사전 등록 원본과 한국어 주석판의 파일 전체 SHA-256이다. 두 판의 프롬프트·채점 코드는 같다.
PROTOCOL_COMMENT_REVISION = (
    "1e65ebd25a051116455abe723f7e990d93b1a102b62a8cfce4b550f1193d2f1f",
    "510bab8b326aadd19703123ddd7bd6702eb34e09d0c594b71a1c1bd526642548",
)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def instructions(trial, brief):
    prompt = trial.prompt()
    if brief == "module-line":
        prompt = "Begin the source with this exact declaration on its own line: module study;\n" + prompt
    return FLAGS + ["--system-prompt", SYSTEM, "--", prompt]


# 모델 호출 인수를 함께 해시해 서로 다른 지시 조건에서 얻은 첫 초안이 같은 실험으로 합쳐지지 않게 한다.
def fingerprint(trial, brief):
    return digest(json.dumps(instructions(trial, brief), ensure_ascii=False).encode())


def matches_protocol(recorded):
    """기록한 파일 지문을 대조한다. 과거 초안은 확인된 한국어 주석판에서도 재생할 수 있다."""
    current = digest((HERE / "protocol.py").read_bytes())
    return recorded == current or (recorded, current) == PROTOCOL_COMMENT_REVISION


# 보관한 원문과 호출 기록의 다이제스트를 대조한다. 재시도할 때 완료된 관측을 다시 생성할지 판단하는 근거다.
def read_trial(root, trial, expected_brief=None):
    folder = root / trial.name
    source = (folder / "draft.sal").read_bytes()
    call = json.loads((folder / "call.json").read_text(encoding="utf-8"))
    if not isinstance(call, dict):
        raise ValueError(f"{trial.name}: invalid call record")
    brief = call.get("brief", "original")  # 사전 등록된 첫 번째 표본은 두 번째 조건보다 앞선다.
    if (call["trial"] != trial.name or call["source_sha256"] != digest(source)
            or brief not in BRIEF_VERSIONS or (expected_brief and expected_brief != brief)
            or call["prompt_sha256"] != fingerprint(trial, brief)
            or not matches_protocol(call["protocol_sha256"])):
        raise ValueError(f"{trial.name}: source or protocol fingerprint mismatch")
    if not call["model"].startswith("claude-opus-") or call["turns"] != 1:
        raise ValueError(f"{trial.name}: expected one Opus turn")
    tokens = call["tokens"]
    if not isinstance(tokens, dict) or any(type(tokens.get(k)) is not int or tokens[k] < 0 for k in
            ("inputTokens", "cacheCreationInputTokens", "cacheReadInputTokens", "outputTokens")):
        raise ValueError(f"{trial.name}: incomplete token accounting")
    return source.decode(), call


def generate(cli, version, trial, root, brief):
    # 작성자는 공통 참고 자료, 과제 설명, 요청된 스타일만 받는다.
    # 도구, 이전 초안, 숨겨진 드라이버, 채점 결과는 제공하지 않는다.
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
    # 원래 응답과 그 집계 정보를 함께 게시한다. 재시도해도 완료된 각 첫 초안은
    # 프로그램이 컴파일에 실패하더라도 그대로 남는다.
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
        cli = os.path.abspath(cli)  # CLI shim이 쓰는 이름을 유지한다.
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
