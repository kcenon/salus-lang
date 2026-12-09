from __future__ import annotations

import json
import pathlib
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
DEVCONTAINER = ROOT / ".devcontainer/devcontainer.json"
DOCKERFILE = ROOT / "Dockerfile"
DOC = ROOT / "docs/container.md"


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

    def test_container_doc_mentions_devcontainer(self) -> None:
        text = DOC.read_text(encoding="utf-8")
        self.assertIn(".devcontainer/devcontainer.json", text)


if __name__ == "__main__":
    unittest.main()
