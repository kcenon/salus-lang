from __future__ import annotations

import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
DOCKERFILE = ROOT / "Dockerfile"
DOCKERIGNORE = ROOT / ".dockerignore"
WORKFLOW = ROOT / ".github/workflows/docker-multiarch.yml"
DOC = ROOT / "docs/container.md"


class MultiplatformDockerContractTest(unittest.TestCase):
    def test_dockerfile_multistage_and_arch_awareness(self) -> None:
        self.assertTrue(DOCKERFILE.is_file(), "Dockerfile must exist at repository root")
        text = DOCKERFILE.read_text(encoding="utf-8")

        stages = re.findall(r"^FROM\s+\S+\s+AS\s+(\S+)", text, flags=re.MULTILINE)
        self.assertEqual(stages, ["builder", "cli", "dev"])

        # Multi-arch BuildKit args
        self.assertIn("ARG TARGETARCH", text)
        self.assertIn("ARG TARGETPLATFORM", text)

        # Compiler + runtime co-location contract for native_build.cpp compiler_path()
        self.assertIn("/usr/local/lib/salus/salus", text)
        self.assertIn("/usr/local/lib/salus/libsalus_rt.a", text)
        self.assertIn("ln -s /usr/local/lib/salus/salus /usr/local/bin/salus", text)
        self.assertIn("/usr/local/lib/salus/libsalus_rt_sanitized.a", text)
        self.assertIn('org.opencontainers.image.licenses="Apache-2.0 WITH LLVM-exception"', text)
        self.assertIn("/usr/local/lib/salus/share/salus/licenses/", text)
        for notice in ("LICENSE", "NOTICE", "TRADEMARKS.md", "THIRD-PARTY-NOTICES.txt"):
            self.assertIn(notice, text)

        # Non-root runtime user
        self.assertIn("useradd", text)
        self.assertIn("USER salus", text)
        self.assertIn('ENTRYPOINT ["salus"]', text)

    def test_dockerignore_excludes_local_build_artifacts(self) -> None:
        self.assertTrue(DOCKERIGNORE.is_file(), ".dockerignore must exist")
        lines = {line.strip() for line in DOCKERIGNORE.read_text(encoding="utf-8").splitlines() if line.strip()}
        for required in (".git", "build", "compiler/prototype/build*", "**/__pycache__", "default.profraw"):
            self.assertIn(required, lines)

    def test_workflow_uses_native_amd64_and_arm64_runners_and_manifest_merge(self) -> None:
        self.assertTrue(WORKFLOW.is_file(), "docker-multiarch.yml must exist")
        text = WORKFLOW.read_text(encoding="utf-8")

        # Native runners (no QEMU emulation required)
        self.assertIn("runner: ubuntu-latest", text)
        self.assertIn("runner: ubuntu-24.04-arm", text)
        self.assertIn("platform: linux/amd64", text)
        self.assertIn("platform: linux/arm64", text)
        self.assertNotIn("setup-qemu-action", text)

        # Both cli and dev targets built and tested
        self.assertIn("target: cli", text)
        self.assertIn("target: dev", text)
        self.assertIn("module smoke;", text)
        self.assertIn("build --release", text)
        self.assertIn("build --sanitize-native", text)

        # OCI Image Index merge + supply-chain attestations
        self.assertIn("push-by-digest=true", text)
        self.assertIn("sbom: true", text)
        self.assertIn("provenance: mode=max", text)
        self.assertIn("docker buildx imagetools create", text)
        self.assertIn("docker buildx imagetools inspect", text)

    def test_container_doc_exists_and_documents_tiers(self) -> None:
        self.assertTrue(DOC.is_file(), "docs/container.md must exist")
        text = DOC.read_text(encoding="utf-8")
        for token in ("linux/amd64", "linux/arm64", "Tier 1", "Tier 2", "--target cli", "--target dev"):
            self.assertIn(token, text)


if __name__ == "__main__":
    unittest.main()
