"""Tests for #66 (provenance), #67 (CycloneDX SBOM/SOUP), and #70 (deployment integrity verification)."""
from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SALUS = Path(sys.argv[1]) if len(sys.argv) > 1 and not sys.argv[1].startswith("-") else ROOT / "compiler/prototype/build/salus"


def run_salus(*args: str, env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(SALUS), *args], text=True, capture_output=True, check=False, env=env)


class TestCliSbomProvenance(unittest.TestCase):
    def test_verify_binary_requires_one_top_level_digest(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            binary, prov = Path(tmp) / "sample", Path(tmp) / "record.json"
            binary.write_bytes(b"synthetic sample")
            digest = hashlib.sha256(binary.read_bytes()).hexdigest()
            field = f'"binary_digest":"{digest}"'
            for text in ('{"other":{' + field + '}}', '{' + field + ',' + field + '}',
                         '{' + field + '} trailing', '{"binary_digest":"abc"}', '{"binary_digest":1}'):
                with self.subTest(text=text):
                    prov.write_text(text, encoding="utf-8")
                    result = run_salus("verify-binary", "--provenance", str(prov), str(binary))
                    self.assertEqual((result.returncode, result.stdout), (2, ""))
            prov.write_text(json.dumps({"binary_digest": digest}, indent=2), encoding="utf-8")
            bad_missing = run_salus("verify-binary", "--provenance", str(prov), str(binary))
            self.assertEqual((bad_missing.returncode, bad_missing.stdout), (2, ""))

            prov.write_text(json.dumps({
                "schema": "salus.provenance.v1",
                "profile": "release",
                "reproducible": False,
                "host_release_comparison": "mismatch",
                "binary_digest": digest,
            }, indent=2), encoding="utf-8")
            bad_repro = run_salus("verify-binary", "--provenance", str(prov), str(binary))
            self.assertEqual(bad_repro.returncode, 1)

            prov.write_text(json.dumps({
                "schema": "salus.provenance.v1",
                "profile": "release",
                "reproducible": True,
                "host_release_comparison": "match",
                "binary_digest": digest,
            }, indent=2), encoding="utf-8")
            result = run_salus("verify-binary", "--provenance", str(prov), str(binary))
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(json.loads(result.stdout)["status"], "verified")

    def test_sbom_provenance_and_verify_binary_policies(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            helper = td / "helper.sal"
            helper.write_text("module helper;\nexport fn val() -> i32 { 7 }\n", encoding="utf-8")
            main_f = td / "main.sal"
            main_f.write_text("module app;\nimport helper;\nfn main() -> i32 { io::println(f\"{helper::val()}\"); 0 }\n", encoding="utf-8")
            proj = td / "app.salproj"
            proj.write_text('entry "main.sal";\n', encoding="utf-8")
            lock = td / "salus.lock"
            lock_env = {**os.environ, "SALUS_LOCK_KEY": "test-sbom-lock-key"}
            self.assertEqual(run_salus("pkg", "lock", "-o", str(lock), "helper=helper.sal", env=lock_env).returncode, 0)

            bin_path = td / "app_bin"
            r_build = run_salus("build", "--release", "-o", str(bin_path), str(proj), env=lock_env)
            self.assertEqual(r_build.returncode, 0, r_build.stderr)

            # #67: Deterministic CycloneDX 1.5 SBOM including valid SOUP scope, SPDX license & EOL metadata
            r_sbom1 = run_salus("sbom", "--json", str(proj), env=lock_env)
            r_sbom2 = run_salus("sbom", "--json", str(proj), env=lock_env)
            self.assertEqual(r_sbom1.returncode, 0, r_sbom1.stderr)
            self.assertEqual(r_sbom1.stdout, r_sbom2.stdout)
            sbom = json.loads(r_sbom1.stdout)
            self.assertEqual(sbom["bomFormat"], "CycloneDX")
            self.assertEqual(sbom["specVersion"], "1.5")
            self.assertRegex(
                sbom.get("serialNumber", ""),
                r"^urn:uuid:[0-9a-f]{8}-[0-9a-f]{4}-5[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$",
            )
            for comp in sbom["components"]:
                for lic_entry in comp.get("licenses", []):
                    self.assertNotEqual(lic_entry.get("license", {}).get("id"), "NOASSERTION")
            scopes = {c["scope"] for c in sbom["components"]}
            self.assertTrue(scopes.issubset({"required", "optional", "excluded"}))
            self.assertIn("required", scopes)
            by_name = {c["name"]: c for c in sbom["components"]}
            self.assertEqual(by_name["helper"]["licenses"], [{"license": {"name": "NOASSERTION"}}])
            self.assertEqual(by_name["host-libc-libcxx"]["licenses"], [{"license": {"name": "NOASSERTION"}}])
            expected_statuses = {
                "salus": ("pre-release", "active"),
                "libsalus_rt": ("pre-release", "active"),
                "picosha2": ("unmaintained",),
                "monocypher": ("unknown", "active"),
                "helper": ("unknown",),
            }
            for req_soup in ("monocypher", "picosha2", "libsalus_rt", "helper"):
                self.assertIn(req_soup, by_name)
                props = {p["name"]: p["value"] for p in by_name[req_soup].get("properties", [])}
                self.assertIn(props.get("salus:component_class"), ("soup", "runtime"))
                self.assertIn(props.get("salus:support_status"), expected_statuses[req_soup])
                self.assertEqual(props.get("salus:eol_date"), "unknown")
                self.assertTrue(by_name[req_soup].get("licenses"))
            for host_comp in ("host-clang-llvm", "host-libc-libcxx"):
                self.assertIn(host_comp, by_name)
                hprops = {p["name"]: p["value"] for p in by_name[host_comp].get("properties", [])}
                self.assertEqual(hprops.get("salus:support_status"), "host-managed")
                self.assertEqual(hprops.get("salus:eol_date"), "unknown")
                self.assertEqual(hprops.get("salus:hash_status"), "host-dynamic-library")
            sbom_dump = json.dumps(sbom)
            for fake_date in ("2028-12-31", "2029-12-31", "2029-09-07", "2030-12-31"):
                self.assertNotIn(fake_date, sbom_dump)
            self.assertEqual(
                by_name["salus"]["hashes"],
                [{"alg": "SHA-256", "content": hashlib.sha256(SALUS.read_bytes()).hexdigest()}],
            )
            self.assertEqual(by_name["salus"]["licenses"], [{"expression": "Apache-2.0 WITH LLVM-exception"}])
            self.assertEqual(by_name["monocypher"]["licenses"], [{"expression": "BSD-2-Clause OR CC0-1.0"}])
            self.assertEqual(
                by_name["libsalus_rt"]["licenses"],
                [{"expression": "Apache-2.0 WITH LLVM-exception"}],
            )
            lock_json = ROOT / "runtime/adapters/kcenon.lock.json"
            r_sbom_k = run_salus("sbom", "--json", "--kcenon-lock", str(lock_json), str(proj), env=lock_env)
            self.assertEqual(r_sbom_k.returncode, 0, r_sbom_k.stderr)
            k_by_name = {c["name"]: c for c in json.loads(r_sbom_k.stdout)["components"]}
            k_names = [n for n in k_by_name if n.startswith("kcenon/")]
            self.assertEqual(len(k_names), 9)
            for k_name in k_names:
                self.assertEqual(
                    k_by_name[k_name]["licenses"],
                    [{"expression": "Apache-2.0 WITH LLVM-exception"}],
                )
            self.assertIn("simdutf", k_by_name)
            self.assertEqual(k_by_name["simdutf"]["version"], "5.2.5")
            self.assertEqual(k_by_name["simdutf"]["licenses"], [{"expression": "Apache-2.0 OR MIT"}])
            self.assertEqual(k_by_name["sqlite3"]["licenses"], [{"license": {"id": "blessing"}}])
            sources = {"main.sal": main_f, "helper.sal": helper, "helper": helper}
            for name, src_path in sources.items():
                digest = hashlib.sha256(src_path.read_bytes()).hexdigest()
                self.assertEqual(by_name[name]["hashes"], [{"alg": "SHA-256", "content": digest}])

            # #66: Deterministic build provenance linking source, lockfile, and binary
            r_prov1 = run_salus("provenance", "-b", str(bin_path), "--json", str(proj), env=lock_env)
            r_prov2 = run_salus("provenance", "-b", str(bin_path), "--json", str(proj), env=lock_env)
            self.assertEqual(r_prov1.returncode, 0, r_prov1.stderr)
            self.assertEqual(r_prov1.stdout, r_prov2.stdout)
            prov = json.loads(r_prov1.stdout)
            self.assertTrue(prov["reproducible"])
            self.assertEqual(prov["profile"], "release")
            self.assertEqual(prov["runtime_backend"], "standalone")
            self.assertEqual(prov["host_release_comparison"], "match")
            self.assertEqual(prov["binary_digest"], hashlib.sha256(bin_path.read_bytes()).hexdigest())
            self.assertIsNotNone(prov["lockfile_digest"])
            self.assertGreater(prov["binary_size"], 0)
            prov_file = td / "provenance.json"
            prov_file.write_text(r_prov1.stdout, encoding="utf-8")

            # #70: Integrity verification — verified, fail-closed, and degraded
            r_ok = run_salus("verify-binary", "--provenance", str(prov_file), str(bin_path))
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            self.assertEqual(json.loads(r_ok.stdout)["status"], "verified")

            # Tamper binary
            with bin_path.open("ab") as fh:
                fh.write(b"\x00tamper")

            changed = run_salus("provenance", "-b", str(bin_path), "--json", str(proj), env=lock_env)
            self.assertEqual(changed.returncode, 0, changed.stderr)
            self.assertFalse(json.loads(changed.stdout)["reproducible"])
            self.assertIsNone(json.loads(changed.stdout)["profile"])
            self.assertEqual(json.loads(changed.stdout)["host_release_comparison"], "mismatch")

            r_fc = run_salus("verify-binary", "--provenance", str(prov_file), "--policy", "fail-closed", str(bin_path))
            self.assertEqual(r_fc.returncode, 1)
            self.assertIn("fail-closed", r_fc.stderr)

            r_deg = run_salus("verify-binary", "--provenance", str(prov_file), "--policy", "degraded", str(bin_path))
            self.assertEqual(r_deg.returncode, 2)
            self.assertEqual(json.loads(r_deg.stdout)["status"], "degraded")

    def test_cl64_shims_relocated_hash_collision_free_and_spdx(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            (td / "a").mkdir()
            (td / "b").mkdir()
            (td / "a/util.sal").write_text("module a.util;\nexport fn x() -> i32 { 1 }\n", encoding="utf-8")
            (td / "b/util.sal").write_text("module b.util;\nexport fn y() -> i32 { 2 }\n", encoding="utf-8")
            app_sal = td / "main.sal"
            app_sal.write_text(
                "module app;\n"
                "import a.util;\n"
                "import b.util as b_util;\n"
                "import salus.framing;\n"
                "import salus.audit;\n"
                "import salus.db;\n"
                "import salus.tls;\n"
                "import salus.dicom;\n"
                "fn main() -> i32 { util::x() + b_util::y() }\n",
                encoding="utf-8",
            )
            r_cdx = run_salus("sbom", "--json", str(app_sal))
            self.assertEqual(r_cdx.returncode, 0, r_cdx.stderr)
            cdx = json.loads(r_cdx.stdout)
            names = [c["name"] for c in cdx["components"]]
            self.assertEqual(len(names), len(set(names)), "component names must not collide")
            self.assertIn("a/util.sal", names)
            self.assertIn("b/util.sal", names)
            by_name = {c["name"]: c for c in cdx["components"]}

            # All 5 active C99 shims appear with real file SHA-256 digests
            for shim_rel in (
                "stdlib/salus/framing_shim.c",
                "stdlib/salus/observability_shim.c",
                "stdlib/salus/sqlite_shim.c",
                "stdlib/salus/tls_http_shim.c",
                "stdlib/salus/pacs_bridge_shim.c",
            ):
                self.assertIn(shim_rel, by_name)
                expected_sha = hashlib.sha256((ROOT / shim_rel).read_bytes()).hexdigest()
                self.assertEqual(by_name[shim_rel]["hashes"], [{"alg": "SHA-256", "content": expected_sha}])

            # SPDX 2.3 format is deterministic and matches CycloneDX component set
            r_spdx1 = run_salus("sbom", "--format", "spdx", str(app_sal))
            r_spdx2 = run_salus("sbom", "--format", "spdx", str(app_sal))
            self.assertEqual(r_spdx1.returncode, 0, r_spdx1.stderr)
            self.assertEqual(r_spdx1.stdout, r_spdx2.stdout)
            spdx = json.loads(r_spdx1.stdout)
            self.assertEqual(spdx["spdxVersion"], "SPDX-2.3")
            self.assertEqual(spdx["dataLicense"], "CC0-1.0")
            self.assertEqual(spdx["SPDXID"], "SPDXRef-DOCUMENT")
            spdx_by_name = {p["name"]: p for p in spdx["packages"]}
            self.assertEqual(set(spdx_by_name), set(by_name))
            described = {rel["relatedSpdxElement"] for rel in spdx["relationships"] if rel["relationshipType"] == "DESCRIBES"}
            self.assertEqual(described, {p["SPDXID"] for p in spdx["packages"]})
            mono_props = {p["name"]: p["value"] for p in by_name["monocypher"].get("properties", [])}
            mono_status = mono_props["salus:support_status"]
            self.assertIn(f"salus:support_status={mono_status}", spdx_by_name["monocypher"]["comment"])
            self.assertIn("salus:eol_date=unknown", spdx_by_name["monocypher"]["comment"])
            spdx_dump = json.dumps(spdx)
            for fake_date in ("2028-12-31", "2029-12-31", "2029-09-07", "2030-12-31"):
                self.assertNotIn(fake_date, spdx_dump)

            r_bad_fmt = run_salus("sbom", "--format", "unknown", str(app_sal))
            self.assertEqual(r_bad_fmt.returncode, 2)

            # Custom kcenon.lock.json proves licenses come from lockfile (not hardcoded) and shims are excluded
            custom_doc = json.loads((ROOT / "runtime/adapters/kcenon.lock.json").read_text(encoding="utf-8"))
            custom_doc["repositories"]["common_system"]["license"] = "BSD-3-Clause"
            custom_lock = td / "custom.lock.json"
            custom_lock.write_text(json.dumps(custom_doc), encoding="utf-8")
            r_custom = run_salus("sbom", "--json", "--kcenon-lock", str(custom_lock), str(app_sal))
            self.assertEqual(r_custom.returncode, 0, r_custom.stderr)
            c_by_name = {c["name"]: c for c in json.loads(r_custom.stdout)["components"]}
            self.assertEqual(c_by_name["kcenon/common_system"]["licenses"], [{"license": {"id": "BSD-3-Clause"}}])
            self.assertNotIn("stdlib/salus/sqlite_shim.c", c_by_name)

            # Relocated compiler binary without sibling libsalus_rt.a does not fabricate bogus placeholder string hashes
            reloc_bin = td / "salus_relocated"
            shutil.copy2(SALUS, reloc_bin)
            reloc_bin.chmod(0o755)
            plain_sal = td / "plain.sal"
            plain_sal.write_text("module plain;\nfn main() -> i32 { 0 }\n", encoding="utf-8")
            r_reloc = subprocess.run([str(reloc_bin), "sbom", "--json", str(plain_sal)], text=True, capture_output=True, check=False)
            self.assertEqual(r_reloc.returncode, 0, r_reloc.stderr)
            rel_by = {c["name"]: c for c in json.loads(r_reloc.stdout)["components"]}
            self.assertEqual(rel_by["monocypher"]["hashes"], by_name["monocypher"]["hashes"])
            self.assertEqual(rel_by["picosha2"]["hashes"], by_name["picosha2"]["hashes"])
            self.assertNotIn("hashes", rel_by["libsalus_rt"])
            rt_props = {p["name"]: p["value"] for p in rel_by["libsalus_rt"]["properties"]}
            self.assertEqual(rt_props["salus:hash_status"], "unavailable-relocated")

            # Provenance supports --backend kcenon instead of emitting "unsupported-backend"
            fake_bin = td / "fake.bin"
            fake_bin.write_bytes(b"binary")
            r_kprov = run_salus("provenance", "-b", str(fake_bin), "--backend", "kcenon", "--json", str(plain_sal))
            self.assertEqual(r_kprov.returncode, 0, r_kprov.stderr)
            kprov = json.loads(r_kprov.stdout)
            self.assertEqual(kprov["runtime_backend"], "kcenon")
            self.assertIn(kprov["host_release_comparison"], ("mismatch", "unavailable"))
            self.assertNotEqual(kprov["host_release_comparison"], "unsupported-backend")

    def test_sbom_kcenon_adapters_filtering_and_icu4c(self) -> None:
        with tempfile.TemporaryDirectory() as td_str:
            td = Path(td_str)
            plain = td / "plain.sal"
            plain.write_text("module plain;\nfn main() -> i32 { 0 }\n", encoding="utf-8")
            lock_json = ROOT / "runtime/adapters/kcenon.lock.json"

            # Pool only -> common_system, thread_system, simdutf; excludes unrelated repos and host libs
            r_pool = run_salus(
                "sbom", "--json", "--backend", "kcenon", "--kcenon-adapters", "pool",
                "--kcenon-lock", str(lock_json), str(plain),
            )
            self.assertEqual(r_pool.returncode, 0, r_pool.stderr)
            pool_names = {c["name"] for c in json.loads(r_pool.stdout)["components"]}
            self.assertIn("kcenon/common_system", pool_names)
            self.assertIn("kcenon/thread_system", pool_names)
            self.assertIn("simdutf", pool_names)
            for absent in ("kcenon/pacs_system", "kcenon/database_system", "kcenon/network_system", "sqlite3", "openssl", "icu4c"):
                self.assertNotIn(absent, pool_names)

            # PACS adapter on a plain file without `import salus.dicom` still includes network_system, icu4c and openssl
            r_pacs = run_salus(
                "sbom", "--json", "--kcenon-adapters=pacs", "--kcenon-lock", str(lock_json), str(plain),
            )
            self.assertEqual(r_pacs.returncode, 0, r_pacs.stderr)
            pacs_names = {c["name"] for c in json.loads(r_pacs.stdout)["components"]}
            for req in ("kcenon/common_system", "kcenon/pacs_system", "kcenon/pacs_bridge", "kcenon/container_system",
                        "kcenon/thread_system", "kcenon/network_system", "openssl", "icu4c", "simdutf"):
                self.assertIn(req, pacs_names)
            self.assertNotIn("sqlite3", pacs_names)

            # Unknown adapter token or standalone combination fails cleanly with exit 2
            r_bad = run_salus(
                "sbom", "--json", "--backend", "kcenon", "--kcenon-adapters", "bogus",
                "--kcenon-lock", str(lock_json), str(plain),
            )
            self.assertEqual(r_bad.returncode, 2)
            r_comma = run_salus("sbom", "--json", "--backend", "kcenon", "--kcenon-adapters", ",", str(plain))
            self.assertEqual(r_comma.returncode, 2)
            r_standalone = run_salus("sbom", "--backend", "standalone", "--kcenon-adapters", "pool", str(plain))
            self.assertEqual(r_standalone.returncode, 2)

            # Omitted --kcenon-adapters vs explicit --kcenon-adapters all produce identical inventories
            r_omitted = run_salus("sbom", "--json", "--backend", "kcenon", "--kcenon-lock", str(lock_json), str(plain))
            r_all = run_salus("sbom", "--json", "--backend", "kcenon", "--kcenon-adapters", "all",
                              "--kcenon-lock", str(lock_json), str(plain))
            self.assertEqual(r_omitted.returncode, 0, r_omitted.stderr)
            self.assertEqual(r_all.returncode, 0, r_all.stderr)
            self.assertEqual(
                [(c["name"], c.get("version"), c.get("hashes")) for c in json.loads(r_omitted.stdout)["components"]],
                [(c["name"], c.get("version"), c.get("hashes")) for c in json.loads(r_all.stdout)["components"]],
            )

            # Extended lockfile filters identically for omitted vs explicit `all`
            extended_doc = json.loads(lock_json.read_text(encoding="utf-8"))
            extended_doc["repositories"]["extra_system"] = {
                "commit_sha": "b" * 40,
                "ref": "main",
                "repo": "https://github.com/kcenon/extra_system.git",
                "license": "MIT",
            }
            extended_doc.setdefault("transitive_soup", {})["extra_dep"] = {
                "commit_sha": "c" * 40,
                "version": "1.0.0",
                "repo": "https://github.com/example/extra_dep.git",
                "license": "MIT",
            }
            extended_lock = td / "extended.lock.json"
            extended_lock.write_text(json.dumps(extended_doc), encoding="utf-8")
            r_ext_omitted = run_salus("sbom", "--json", "--backend", "kcenon", "--kcenon-lock", str(extended_lock), str(plain))
            r_ext_all = run_salus("sbom", "--json", "--backend", "kcenon", "--kcenon-adapters", "all",
                                  "--kcenon-lock", str(extended_lock), str(plain))
            self.assertEqual(r_ext_omitted.returncode, 0, r_ext_omitted.stderr)
            self.assertEqual(r_ext_all.returncode, 0, r_ext_all.stderr)
            ext_omitted_names = {c["name"] for c in json.loads(r_ext_omitted.stdout)["components"]}
            ext_all_names = {c["name"] for c in json.loads(r_ext_all.stdout)["components"]}
            self.assertEqual(ext_omitted_names, ext_all_names)
            self.assertNotIn("kcenon/extra_system", ext_omitted_names)
            self.assertNotIn("extra_dep", ext_omitted_names)

            # Mixed-mode fallback shims (M4): pool adapter + imported db/dicom keeps standalone shims and drops icu4c
            mixed = td / "mixed.sal"
            mixed.write_text(
                "module mixed;\nimport salus.db;\nimport salus.dicom;\nfn main() -> i32 { 0 }\n",
                encoding="utf-8",
            )
            r_mix_cdx = run_salus(
                "sbom", "--json", "--backend", "kcenon", "--kcenon-adapters", "pool",
                "--kcenon-lock", str(lock_json), str(mixed),
            )
            self.assertEqual(r_mix_cdx.returncode, 0, r_mix_cdx.stderr)
            mix_names = {c["name"] for c in json.loads(r_mix_cdx.stdout)["components"]}
            for req in ("kcenon/common_system", "kcenon/thread_system", "simdutf",
                        "stdlib/salus/sqlite_shim.c", "stdlib/salus/pacs_bridge_shim.c", "sqlite3", "openssl"):
                self.assertIn(req, mix_names)
            for absent in ("icu4c", "kcenon/database_system", "kcenon/pacs_system"):
                self.assertNotIn(absent, mix_names)

            # SPDX reflects filtered inventory & produces distinct documentNamespace per adapter selection (m3)
            r_spdx_pool = run_salus(
                "sbom", "--format", "spdx", "--backend", "kcenon", "--kcenon-adapters", "pool",
                "--kcenon-lock", str(lock_json), str(mixed),
            )
            r_spdx_pool_implicit = run_salus(
                "sbom", "--format", "spdx", "--kcenon-adapters=pool",
                "--kcenon-lock", str(lock_json), str(mixed),
            )
            r_spdx_pacs = run_salus(
                "sbom", "--format", "spdx", "--backend", "kcenon", "--kcenon-adapters", "pacs",
                "--kcenon-lock", str(lock_json), str(mixed),
            )
            self.assertEqual(r_spdx_pool.returncode, 0, r_spdx_pool.stderr)
            self.assertEqual(r_spdx_pool_implicit.returncode, 0, r_spdx_pool_implicit.stderr)
            self.assertEqual(r_spdx_pacs.returncode, 0, r_spdx_pacs.stderr)
            spdx_pool = json.loads(r_spdx_pool.stdout)
            spdx_pool_implicit = json.loads(r_spdx_pool_implicit.stdout)
            spdx_pacs = json.loads(r_spdx_pacs.stdout)
            self.assertEqual(spdx_pool["documentNamespace"], spdx_pool_implicit["documentNamespace"])
            self.assertNotEqual(spdx_pool["documentNamespace"], spdx_pacs["documentNamespace"])
            spdx_pool_names = {p["name"] for p in spdx_pool["packages"]}
            self.assertEqual(spdx_pool_names, mix_names)

            # SPDX documentNamespace also reflects license-only changes
            alt_lic_doc = json.loads(lock_json.read_text(encoding="utf-8"))
            alt_lic_doc["repositories"]["common_system"]["license"] = "MIT"
            alt_lic_lock = td / "alt_lic.lock.json"
            alt_lic_lock.write_text(json.dumps(alt_lic_doc), encoding="utf-8")
            r_spdx_alt = run_salus(
                "sbom", "--format", "spdx", "--backend", "kcenon", "--kcenon-adapters", "pool",
                "--kcenon-lock", str(alt_lic_lock), str(mixed),
            )
            self.assertEqual(r_spdx_alt.returncode, 0, r_spdx_alt.stderr)
            self.assertNotEqual(spdx_pool["documentNamespace"], json.loads(r_spdx_alt.stdout)["documentNamespace"])

            # Incomplete custom lockfile fails for both omitted and explicit `all` (and specific adapters)
            partial_lock = td / "partial.lock.json"
            partial_lock.write_text(json.dumps({
                "schema": "salus.kcenon.lock.v1",
                "default_ref": "main",
                "release_ref": "main",
                "repositories": {
                    "common_system": {
                        "commit_sha": "a" * 40,
                        "ref": "main",
                        "repo": "https://github.com/kcenon/common_system.git",
                    },
                },
            }), encoding="utf-8")
            for extra_args in (
                ["--kcenon-adapters", "pool"],
                ["--kcenon-adapters", "all"],
                [],
            ):
                r_incomplete = run_salus(
                    "sbom", "--json", "--backend", "kcenon", *extra_args,
                    "--kcenon-lock", str(partial_lock), str(plain),
                )
                self.assertEqual(r_incomplete.returncode, 2, extra_args)
                self.assertIn("missing required repository", r_incomplete.stderr)

            # Relocated compiler binary with runtime_backend "kcenon" (and no kcenon_adapters) requires kcenon.lock.json
            reloc_bin = td / "salus_reloc_manifest"
            shutil.copy2(SALUS, reloc_bin)
            reloc_bin.chmod(0o755)
            kproj = td / "kcenon_only.salproj"
            kproj.write_text('entry "plain.sal";\nruntime_backend "kcenon";\n', encoding="utf-8")
            clean_env = {k: v for k, v in os.environ.items() if k not in ("SALUS_STDLIB_DIR", "SALUS_HOME")}
            r_kproj = subprocess.run([str(reloc_bin), "sbom", "--json", str(kproj)], text=True, capture_output=True, check=False, env=clean_env)
            self.assertEqual(r_kproj.returncode, 2, r_kproj.stderr)
            self.assertIn("kcenon.lock.json", r_kproj.stderr)

            # Lockless PACS build report still emits icu4c when lockfile is unavailable
            libs_rt_src = SALUS.parent / "libsalus_rt.a"
            clang_bin = os.environ.get("SALUS_CLANGXX") or shutil.which("clang++")
            ar_bin = shutil.which("ar")
            if libs_rt_src.is_file() and clang_bin and ar_bin:
                rt_dir = td / "reloc_build"
                rt_dir.mkdir()
                rel_b_bin = rt_dir / "salus"
                shutil.copy2(SALUS, rel_b_bin)
                rel_b_bin.chmod(0o755)
                shutil.copy2(libs_rt_src, rt_dir / "libsalus_rt.a")
                pacs_pref = td / "lockless_pacs_prefix"
                pacs_pref.mkdir()
                dummy_c = td / "dummy_pacs.c"
                dummy_o = td / "dummy_pacs.o"
                dummy_c.write_text("void salus_dummy_pacs(void) {}\n", encoding="utf-8")
                subprocess.run([clang_bin, "-x", "c", "-c", str(dummy_c), "-o", str(dummy_o)], check=True)
                subprocess.run([ar_bin, "rcs", str(pacs_pref / "libpacs_mock.a"), str(dummy_o)], check=True)
                (pacs_pref / "salus-kcenon-links.v1").write_text(
                    "# salus.kcenon.links.v1\n[adapter:pacs]\n@archive:libpacs_mock.a\n",
                    encoding="utf-8",
                )
                lockless_report = td / "lockless_pacs_report"
                lockless_out = td / "lockless_pacs_out"
                r_lockless_bld = subprocess.run(
                    [
                        str(rel_b_bin), "build", "--backend=kcenon", "--kcenon-adapter=pacs",
                        "--kcenon-prefix", str(pacs_pref), "--report", str(lockless_report),
                        "-o", str(lockless_out), str(plain),
                    ],
                    env=clean_env,
                    text=True,
                    capture_output=True,
                    check=False,
                )
                self.assertEqual(r_lockless_bld.returncode, 0, r_lockless_bld.stderr)
                lockless_sbom = json.loads((lockless_report / "sbom.cdx.json").read_text(encoding="utf-8"))
                lockless_names = {c["name"] for c in lockless_sbom["components"]}
                self.assertIn("icu4c", lockless_names)
                self.assertIn("openssl", lockless_names)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
