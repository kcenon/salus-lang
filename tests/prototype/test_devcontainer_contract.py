from __future__ import annotations

import json
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
DEVCONTAINER = ROOT / ".devcontainer/devcontainer.json"
DOCKERFILE = ROOT / "Dockerfile"
DOC = ROOT / "docs/container.md"
GITIGNORE = ROOT / ".gitignore"
VSCODE_LAUNCH = ROOT / ".vscode/launch.json"
VSCODE_TASKS = ROOT / ".vscode/tasks.json"
VSCODE_EXTENSIONS = ROOT / ".vscode/extensions.json"


class DevContainerContractTest(unittest.TestCase):
    def test_devcontainer_json_valid_and_aligned_with_dockerfile(self) -> None:
        self.assertTrue(DEVCONTAINER.is_file(), ".devcontainer/devcontainer.json must exist")
        data = json.loads(DEVCONTAINER.read_text(encoding="utf-8"))

        build = data.get("build", {})
        self.assertEqual(build.get("dockerfile"), "../Dockerfile")
        self.assertEqual(build.get("context"), "..")
        self.assertEqual(build.get("target"), "dev")

        dockerfile_text = DOCKERFILE.read_text(encoding="utf-8")
        self.assertIn("AS dev", dockerfile_text)
        self.assertEqual(data.get("remoteUser"), "salus")
        self.assertIn("USER salus", dockerfile_text)

        # Ensure ptrace/seccomp args are present for ASan/UBSan inside container
        run_args = data.get("runArgs", [])
        self.assertIn("--cap-add=SYS_PTRACE", run_args)
        self.assertIn("--security-opt=seccomp=unconfined", run_args)

        env = data.get("containerEnv", {})
        self.assertEqual(env.get("SALUS_CLANGXX"), "/usr/bin/clang++")

        extensions = data.get("customizations", {}).get("vscode", {}).get("extensions", [])
        for ext_id in ("llvm-vs-code-extensions.vscode-clangd", "vadimcn.vscode-lldb", "ms-python.python", "ms-python.debugpy"):
            self.assertIn(ext_id, extensions)

    def test_vscode_and_antigravity_launch_tasks_and_extensions_contract(self) -> None:
        for path in (VSCODE_LAUNCH, VSCODE_TASKS, VSCODE_EXTENSIONS):
            self.assertTrue(path.is_file(), f"Missing shared IDE config: {path}")

        launch_doc = json.loads(VSCODE_LAUNCH.read_text(encoding="utf-8"))
        tasks_doc = json.loads(VSCODE_TASKS.read_text(encoding="utf-8"))
        ext_doc = json.loads(VSCODE_EXTENSIONS.read_text(encoding="utf-8"))

        configs = launch_doc.get("configurations", [])
        self.assertTrue(isinstance(configs, list) and configs)

        salus_cfgs = [c for c in configs if c.get("type") == "salus"]
        self.assertTrue(any(c.get("program") == "${file}" and c.get("runMode") == "mir" for c in salus_cfgs))
        self.assertTrue(any(c.get("program") == "${file}" and c.get("runMode") == "ast" for c in salus_cfgs))
        self.assertTrue(any(c.get("program") == "${file}" and c.get("runMode") == "native" for c in salus_cfgs))
        for prog in (
            "${workspaceFolder}/examples/prototype.sal",
            "${workspaceFolder}/examples/hospital_gateway/main.sal",
            "${workspaceFolder}/examples/modules/infusion.salproj",
        ):
            self.assertTrue(any(c.get("program") == prog for c in salus_cfgs), f"missing launch target {prog}")

        types = {c.get("type") for c in configs}
        for req_type in ("salus", "extensionHost", "lldb", "debugpy"):
            self.assertIn(req_type, types)

        task_labels = {t.get("label") for t in tasks_doc.get("tasks", []) if t.get("label")}
        for cfg in configs:
            pre = cfg.get("preLaunchTask")
            if pre:
                self.assertIn(pre, task_labels, f"preLaunchTask {pre!r} missing from tasks.json")

        recs = ext_doc.get("recommendations", [])
        self.assertIn("salus-lang.salus", recs)
        self.assertIn("vadimcn.vscode-lldb", recs)

        gitignore_lines = GITIGNORE.read_text(encoding="utf-8").splitlines()
        self.assertIn("/.vscode/*", gitignore_lines)
        for unignored in ("!/.vscode/launch.json", "!/.vscode/tasks.json", "!/.vscode/extensions.json"):
            self.assertIn(unignored, gitignore_lines)

    def test_container_doc_mentions_devcontainer(self) -> None:
        text = DOC.read_text(encoding="utf-8")
        self.assertIn(".devcontainer/devcontainer.json", text)


if __name__ == "__main__":
    unittest.main()
