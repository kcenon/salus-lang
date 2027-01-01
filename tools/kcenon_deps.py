#!/usr/bin/env python3
"""Resolve, fetch, and build kcenon ecosystem runtime adapters for Salus.

By default, all adapters track 'main' (from runtime/adapters/kcenon_ecosystem.json).
To test pre-release upstream branches (or a specific tag/SHA), pass --ref develop or set
SALUS_KCENON_REF=develop in the environment.
"""
import argparse
from datetime import datetime, timezone
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MANIFEST_PATH = ROOT / "runtime/adapters/kcenon_ecosystem.json"
DEFAULT_LOCK_PATH = ROOT / "runtime/adapters/kcenon.lock.json"
DEFAULT_CACHE_DIR = ROOT / ".salus-build/kcenon"
DEFAULT_BUILD_DIR = ROOT / ".salus-build/kcenon-build"
BUILD_STAMP_SCHEMA = "salus.build_stamp.v2"
LINK_MANIFEST_NAME = "salus-kcenon-links.v1"
LINK_MANIFEST_HEADER = "# salus.kcenon.links.v1"

ADAPTER_SPECS = {
    "pool": {
        "repos": ["common_system", "thread_system"],
        "cmake_option": "SALUS_USE_KCENON_THREAD",
        "target": "salus_rt_kcenon_pool",
        "adapter_archive": "libsalus_rt_kcenon_pool.a",
        "dep_archives": ["lib/libthread_system.a"],
        "override_weak": True,
    },
    "container": {
        "repos": ["common_system", "container_system"],
        "cmake_option": "SALUS_USE_KCENON_CONTAINER",
        "target": "salus_rt_kcenon_container",
        "adapter_archive": "libsalus_rt_kcenon_container.a",
        "dep_archives": ["libcontainer_system.a"],
        "override_weak": False,
    },
    "observability": {
        "repos": ["common_system", "thread_system", "logger_system", "monitoring_system"],
        "cmake_option": "SALUS_USE_KCENON_LOGGER",
        "target": "salus_rt_kcenon_observability",
        "adapter_archive": "libsalus_rt_kcenon_observability.a",
        "dep_archives": ["liblogger_system.a", "libmonitoring_system.a", "libthread_system.a"],
        "crypto_link": True,
        "override_weak": False,
    },
    "database": {
        "repos": ["common_system", "database_system"],
        "cmake_option": "SALUS_USE_KCENON_DB",
        "target": "salus_rt_kcenon_db",
        "adapter_archive": "libsalus_rt_kcenon_db.a",
        "dep_archives": ["libdatabase.a"],
        "extra_link_args": ["-lsqlite3"],
        "override_weak": False,
    },
    "network": {
        "repos": ["common_system", "network_system"],
        "cmake_option": "SALUS_USE_KCENON_NETWORK",
        "target": "salus_rt_kcenon_net",
        "adapter_archive": "libsalus_rt_kcenon_net.a",
        "dep_archives": [
            "libkcenon_network_facade.a",
            "libkcenon_network_http.a",
            "libkcenon_network_ws.a",
            "libkcenon_network_tls.a",
            "libkcenon_network.a",
            "libkcenon_network_core.a",
            "libkcenon_network_integration.a",
            "libkcenon_network_backend_os.a",
        ],
        "openssl_link": True,
        "override_weak": False,
    },
    "pacs": {
        "repos": ["common_system", "thread_system", "container_system", "network_system", "pacs_system", "pacs_bridge"],
        "cmake_option": "SALUS_USE_KCENON_PACS",
        "target": "salus_rt_kcenon_pacs",
        "adapter_archive": "libsalus_rt_kcenon_pacs.a",
        "dep_archives": [
            "libsalus_pacs_dimse.a",
            "libsalus_pacs_bridge_hl7.a",
            "libpacs_encoding.a",
            "libpacs_core.a",
            "libcontainer_system.a",
            "libthread_system.a",
        ],
        "icu_link": True,
        "openssl_link": True,
        "override_weak": False,
    },
}


def load_manifest(path=MANIFEST_PATH):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def resolve_repositories(manifest, ref_override=None, use_release_ref=False, env=None):
    env_map = os.environ if env is None else env
    env_key = manifest.get("override_env", "SALUS_KCENON_REF")
    env_ref = env_map.get(env_key, "").strip() or None
    default_ref = manifest.get("default_ref", "main")
    release_ref = manifest.get("release_ref", "main")

    resolved = {}
    for name, entry in manifest.get("repositories", {}).items():
        if ref_override:
            effective_ref = ref_override
        elif use_release_ref:
            effective_ref = entry.get("release_ref") or release_ref
        elif env_ref:
            effective_ref = env_ref
        else:
            effective_ref = entry.get("ref") or default_ref

        resolved[name] = {
            "repo": entry["repo"],
            "phase": entry["phase"],
            "effective_ref": effective_ref,
            "release_ref": entry.get("release_ref") or release_ref,
            "fallback_ref": entry.get("fallback_ref") or entry.get("release_ref") or release_ref,
            "opt_in_flag": entry["opt_in_flag"],
            "adapter": entry.get("adapter"),
        }
    return resolved


def _run(cmd, cwd=None, check=True):
    return subprocess.run(cmd, cwd=cwd, text=True, capture_output=True, check=check)


def _validate_git_url(url: str) -> None:
    if not isinstance(url, str) or not url.startswith("https://") or any(c.isspace() for c in url):
        raise RuntimeError(f"invalid kcenon repository URL (https:// required): {url!r}")


def _validate_git_ref(ref: str) -> None:
    if not isinstance(ref, str) or not ref or ref.startswith("-") or any(c.isspace() for c in ref):
        raise RuntimeError(f"invalid git ref or commit SHA: {ref!r}")


def _is_worktree_dirty(repo_dir: Path) -> bool:
    if not (repo_dir / ".git").exists():
        return False
    res = _run(["git", "-C", str(repo_dir), "status", "--porcelain"], check=False)
    return res.returncode != 0 or bool(res.stdout.strip())


def _remote_has_ref(repo_url, ref):
    _validate_git_url(repo_url)
    _validate_git_ref(ref)
    res = _run(["git", "ls-remote", "--heads", "--tags", "--", repo_url, ref], check=False)
    return res.returncode == 0 and bool(res.stdout.strip())


def fetch_repository(name, info, cache_dir, pinned_sha=None):
    cache_dir = Path(cache_dir)
    cache_dir.mkdir(parents=True, exist_ok=True)
    dest = cache_dir / name
    repo_url = info["repo"]
    ref = info["effective_ref"]
    fallback = info.get("fallback_ref", "main")
    _validate_git_url(repo_url)
    _validate_git_ref(ref)
    if fallback:
        _validate_git_ref(fallback)
    if pinned_sha is not None:
        _validate_git_ref(pinned_sha)

    if not dest.exists():
        chosen_ref = ref
        if not _remote_has_ref(repo_url, ref) and fallback and fallback != ref:
            chosen_ref = fallback
        res = _run(
            ["git", "-c", "protocol.ext.allow=never", "-c", "protocol.file.allow=never",
             "clone", "--depth", "1", "--branch", chosen_ref, "--", repo_url, str(dest)],
            check=False,
        )
        if res.returncode != 0:
            raise RuntimeError(f"git clone failed for {name} ({chosen_ref}): {res.stderr.strip()}")
    else:
        chosen_ref = ref
        chk = _run(["git", "-C", str(dest), "rev-parse", "--verify", "--", f"refs/heads/{ref}"], check=False)
        if chk.returncode != 0:
            fetch_res = _run(["git", "-C", str(dest), "fetch", "--depth", "1", "origin", "--", ref], check=False)
            if fetch_res.returncode != 0 and fallback and fallback != ref:
                chosen_ref = fallback
                _run(["git", "-C", str(dest), "fetch", "--depth", "1", "origin", "--", chosen_ref], check=True)
            _run(["git", "-C", str(dest), "checkout", "-B", chosen_ref, "FETCH_HEAD"], check=True)
        else:
            _run(["git", "-C", str(dest), "checkout", chosen_ref, "--"], check=True)

    if pinned_sha:
        co = _run(["git", "-C", str(dest), "checkout", "--force", pinned_sha, "--"], check=False)
        if co.returncode != 0:
            _run(["git", "-C", str(dest), "fetch", "--depth", "1", "origin", "--", pinned_sha], check=True)
            _run(["git", "-C", str(dest), "checkout", "--force", "FETCH_HEAD"], check=True)

    sha = _run(["git", "-C", str(dest), "rev-parse", "HEAD"], check=True).stdout.strip()
    if pinned_sha and sha != pinned_sha:
        raise RuntimeError(f"pinned commit mismatch for {name}: expected {pinned_sha}, got {sha}")
    if _is_worktree_dirty(dest):
        raise RuntimeError(f"dirty working tree in {dest}")
    return {
        "name": name,
        "path": str(dest),
        "ref": chosen_ref,
        "commit_sha": sha,
    }


def write_lockfile(lock_path, manifest, resolved, cache_dir, do_fetch=False):
    lock_file = Path(lock_path)
    existing_doc = {}
    if lock_file.is_file():
        try:
            existing_doc = json.loads(lock_file.read_text(encoding="utf-8"))
        except Exception:
            existing_doc = {}
    existing_repos = existing_doc.get("repositories", {}) if isinstance(existing_doc, dict) else {}

    entries = {}
    for name in sorted(resolved.keys()):
        info = resolved[name]
        dest = Path(cache_dir) / name
        if do_fetch or not (dest / ".git").exists():
            fetched = fetch_repository(name, info, cache_dir)
            sha = fetched["commit_sha"]
            eff_ref = fetched["ref"]
        else:
            sha = _run(["git", "-C", str(dest), "rev-parse", "HEAD"], check=True).stdout.strip()
            branch = _run(["git", "-C", str(dest), "rev-parse", "--abbrev-ref", "HEAD"], check=False).stdout.strip()
            eff_ref = info["effective_ref"] if branch in ("HEAD", "") else branch
        tree_sha = _run(["git", "-C", str(dest), "rev-parse", "HEAD^{tree}"], check=True).stdout.strip()
        tree_sha256 = hashlib.sha256(tree_sha.encode("utf-8")).hexdigest()
        prev_entry = existing_repos.get(name, {}) if isinstance(existing_repos, dict) else {}
        entries[name] = {
            "repo": info["repo"],
            "ref": eff_ref,
            "commit_sha": sha,
            "tree_sha": tree_sha,
            "tree_sha256": tree_sha256,
            "license": prev_entry.get("license", "Apache-2.0 WITH LLVM-exception"),
        }
    doc = {
        "schema": "salus.kcenon.lock.v1",
        "default_ref": manifest.get("default_ref", "main"),
        "release_ref": manifest.get("release_ref", "main"),
        "repositories": entries,
    }
    if isinstance(existing_doc, dict) and isinstance(existing_doc.get("transitive_soup"), dict):
        soup = dict(existing_doc["transitive_soup"])
        if isinstance(soup.get("simdutf"), dict):
            simd_entry = dict(soup["simdutf"])
            simd_dest = Path(cache_dir) / "simdutf"
            if do_fetch and not (simd_dest / ".git").exists():
                simd_info = {
                    "repo": simd_entry["repo"],
                    "effective_ref": simd_entry.get("ref", "v5.2.5"),
                    "fallback_ref": simd_entry.get("ref", "v5.2.5"),
                }
                fetch_repository("simdutf", simd_info, cache_dir, pinned_sha=simd_entry.get("commit_sha"))
            if (simd_dest / ".git").exists():
                simd_sha = _run(["git", "-C", str(simd_dest), "rev-parse", "HEAD"], check=True).stdout.strip()
                simd_tree = _run(["git", "-C", str(simd_dest), "rev-parse", "HEAD^{tree}"], check=True).stdout.strip()
                simd_entry["commit_sha"] = simd_sha
                simd_entry["tree_sha"] = simd_tree
                simd_entry["tree_sha256"] = hashlib.sha256(simd_tree.encode("utf-8")).hexdigest()
            soup["simdutf"] = simd_entry
        doc["transitive_soup"] = soup
    lock_file.parent.mkdir(parents=True, exist_ok=True)
    lock_file.write_text(json.dumps(doc, indent=2) + "\n", encoding="utf-8")
    return doc


def load_lockfile(lock_path):
    doc = json.loads(Path(lock_path).read_text(encoding="utf-8"))
    if doc.get("schema") != "salus.kcenon.lock.v1":
        raise RuntimeError(f"unsupported kcenon lockfile schema: {doc.get('schema')}")
    return doc


def load_transitive_soup(lock_path=DEFAULT_LOCK_PATH):
    p = Path(lock_path)
    if not p.is_file():
        return {}
    doc = load_lockfile(p)
    soup = doc.get("transitive_soup", {})
    return soup if isinstance(soup, dict) else {}


def _verify_locked_checkout(name, entry, cache_dir, mismatches, verified):
    expected = entry.get("commit_sha", "")
    dest = Path(cache_dir) / name
    if not (dest / ".git").exists():
        mismatches.append(f"{name}: checkout missing at {dest}")
        return
    actual = _run(["git", "-C", str(dest), "rev-parse", "HEAD"], check=False).stdout.strip()
    if actual != expected:
        mismatches.append(f"{name}: expected commit {expected}, got {actual}")
        return
    if _is_worktree_dirty(dest):
        mismatches.append(f"{name}: dirty working tree in {dest}")
        return
    expected_tree = entry.get("tree_sha", "")
    expected_tree_sha256 = entry.get("tree_sha256", "")
    if expected_tree or expected_tree_sha256:
        actual_tree = _run(["git", "-C", str(dest), "rev-parse", "HEAD^{tree}"], check=False).stdout.strip()
        actual_tree_sha256 = hashlib.sha256(actual_tree.encode("utf-8")).hexdigest() if actual_tree else ""
        if expected_tree and actual_tree != expected_tree:
            mismatches.append(f"{name}: expected tree {expected_tree}, got {actual_tree}")
            return
        if expected_tree_sha256 and actual_tree_sha256 != expected_tree_sha256:
            mismatches.append(f"{name}: expected tree_sha256 {expected_tree_sha256}, got {actual_tree_sha256}")
            return
    verified[name] = actual


def _check_manifest_lock_alignment(repos, manifest_path, mismatches):
    manifest_p = Path(manifest_path) if manifest_path is not None else None
    if manifest_p is None or not manifest_p.is_file():
        return
    manifest_doc = load_manifest(manifest_p)
    manifest_repos = manifest_doc.get("repositories", {})
    if set(manifest_repos.keys()) != set(repos.keys()):
        mismatches.append(
            f"manifest/lockfile repo set mismatch: manifest={sorted(manifest_repos)} vs lock={sorted(repos)}"
        )
        return
    for name, m_entry in sorted(manifest_repos.items()):
        l_repo = repos[name].get("repo", "")
        m_repo = m_entry.get("repo", "")
        if l_repo != m_repo:
            mismatches.append(f"{name}: repo URL mismatch (lock={l_repo}, manifest={m_repo})")


def verify_lockfile(lock_path, cache_dir, manifest_path=MANIFEST_PATH):
    doc = load_lockfile(lock_path)
    mismatches = []
    verified = {}
    repos = doc.get("repositories", {})
    for name, entry in sorted(repos.items()):
        _verify_locked_checkout(name, entry, cache_dir, mismatches, verified)
    transitive = doc.get("transitive_soup", {})
    if isinstance(transitive, dict):
        for name, entry in sorted(transitive.items()):
            _verify_locked_checkout(name, entry, cache_dir, mismatches, verified)
    _check_manifest_lock_alignment(repos, manifest_path, mismatches)
    simd_entry = transitive.get("simdutf") if isinstance(transitive, dict) else None
    ts_deps_cmake = Path(cache_dir) / "thread_system" / "cmake" / "thread_system_dependencies.cmake"
    if isinstance(simd_entry, dict) and ts_deps_cmake.is_file():
        cmake_text = ts_deps_cmake.read_text(encoding="utf-8")
        m_tag = re.search(r'set\(\s*THREAD_SYSTEM_SIMDUTF_FETCHCONTENT_TAG\s+"([^"]+)"\s*\)', cmake_text)
        if m_tag:
            ts_tag = m_tag.group(1)
            lock_ref = simd_entry.get("ref", "")
            if ts_tag != lock_ref:
                mismatches.append(
                    f"simdutf: ref mismatch between kcenon.lock.json ({lock_ref!r}) and "
                    f"thread_system_dependencies.cmake ({ts_tag!r})"
                )
    return len(mismatches) == 0, verified, mismatches


def _find_archive(build_dir, filename):
    direct = Path(build_dir) / filename
    if direct.is_file():
        return direct
    name = Path(filename).name
    for match in Path(build_dir).rglob(name):
        if match.is_file():
            return match
    raise RuntimeError(f"built archive not found: {filename} under {build_dir}")


def _archive_link_flags(archive_path, force_load=False):
    path_str = str(archive_path)
    if not force_load:
        return [path_str]
    if platform.system() == "Darwin":
        return [f"-Wl,-force_load,{path_str}"]
    return ["-Wl,--whole-archive", path_str, "-Wl,--no-whole-archive"]


def expand_adapters(raw_adapters):
    if not raw_adapters:
        return ["pool"]
    expanded = []
    seen = set()
    for item in raw_adapters:
        for token in item.split(","):
            name = token.strip()
            if not name:
                continue
            if name == "all":
                for k in ADAPTER_SPECS:
                    if k not in seen:
                        seen.add(k)
                        expanded.append(k)
            elif name not in seen:
                seen.add(name)
                expanded.append(name)
    return expanded or ["pool"]


def _try_find_archive(build_dir, filename):
    try:
        return _find_archive(build_dir, filename)
    except RuntimeError:
        return None


def _openssl_lib_dir():
    env_root = os.environ.get("OPENSSL_ROOT_DIR", "").strip()
    if env_root:
        for sub in ("lib", "lib64"):
            cand = Path(env_root) / sub
            if cand.is_dir():
                return str(cand)
    for candidate in ("/opt/homebrew/opt/openssl@3/lib", "/usr/local/opt/openssl@3/lib"):
        if Path(candidate).is_dir():
            return candidate
    return None


def _adapter_system_link_args(spec):
    args = list(spec.get("extra_link_args", []))
    if spec.get("openssl_link") or spec.get("crypto_link"):
        lib_dir = _openssl_lib_dir()
        if lib_dir:
            args.append(f"-L{lib_dir}")
            if platform.system() != "Darwin" and (Path(lib_dir) / "libssl.so").exists():
                args.append(f"-Wl,-rpath,{lib_dir}")
        if spec.get("openssl_link"):
            args.extend(["-lssl", "-lcrypto"])
        else:
            args.append("-lcrypto")
        if platform.system() == "Linux":
            args.append("-ldl")
    if spec.get("icu_link"):
        for candidate in ("/opt/homebrew/opt/icu4c/lib", "/usr/local/opt/icu4c/lib"):
            if Path(candidate).is_dir():
                args.append(f"-L{candidate}")
                break
        args.extend(["-licuuc", "-licudata"])
    return args


def _collect_link_args(adapters, build_dir):
    link_args = []
    built_archives = {}
    seen_L = set()
    simdutf_a = _try_find_archive(build_dir, "libsimdutf.a")
    for adapter_name in adapters:
        spec = ADAPTER_SPECS[adapter_name]
        adapter_a = _find_archive(build_dir, spec["adapter_archive"])
        dep_as = [_find_archive(build_dir, d) for d in spec["dep_archives"]]
        if "thread_system" in spec["repos"] and simdutf_a is not None and simdutf_a not in dep_as:
            dep_as.append(simdutf_a)
        built_archives[adapter_name] = {
            "adapter_archive": str(adapter_a),
            "dep_archives": [str(p) for p in dep_as],
        }
        link_args.extend(_archive_link_flags(adapter_a, force_load=spec.get("override_weak", False)))
        for dep_a in dep_as:
            link_args.append(str(dep_a))
        for flag in _adapter_system_link_args(spec):
            if flag.startswith("-L"):
                if flag not in seen_L:
                    seen_L.add(flag)
                    link_args.append(flag)
            else:
                link_args.append(flag)
    return built_archives, link_args


def _adapter_sources_digest():
    h = hashlib.sha256()
    for base in (ROOT / "runtime/adapters", ROOT / "runtime/abi"):
        if not base.is_dir():
            continue
        for p in sorted(base.iterdir()):
            if p.is_file() and p.suffix in (".c", ".cpp", ".h", ".hpp", ".txt", ".json"):
                h.update(str(p.relative_to(ROOT)).encode("utf-8"))
                h.update(b"\0")
                h.update(p.read_bytes())
                h.update(b"\0")
    return h.hexdigest()


def _file_sha256(path):
    p = Path(path)
    if not p.is_file():
        return ""
    return hashlib.sha256(p.read_bytes()).hexdigest()


def _tool_version(cmd):
    if not shutil.which(cmd):
        return ""
    res = _run([cmd, "--version"], check=False)
    text = (res.stdout or res.stderr or "").strip()
    return text.splitlines()[0] if text else ""


def _collect_upstream_shas(cache_dir, needed_repos):
    shas = {}
    for repo_name in sorted(needed_repos):
        dest = Path(cache_dir) / repo_name
        if dest.is_dir():
            res = _run(["git", "-C", str(dest), "rev-parse", "HEAD"], check=False)
            shas[repo_name] = res.stdout.strip() if res.returncode == 0 else ""
        else:
            shas[repo_name] = ""
    return shas


def _collect_built_archive_digests(adapters, build_dir):
    digests = {}
    needs_simdutf = False
    for adapter_name in adapters:
        spec = ADAPTER_SPECS[adapter_name]
        if "thread_system" in spec["repos"]:
            needs_simdutf = True
        for rel in (spec["adapter_archive"], *spec["dep_archives"]):
            p = _try_find_archive(build_dir, rel)
            if p is not None:
                digests[str(p.relative_to(build_dir).as_posix())] = _file_sha256(p)
    if needs_simdutf:
        simdutf_a = _try_find_archive(build_dir, "libsimdutf.a")
        if simdutf_a is not None:
            digests[str(simdutf_a.relative_to(build_dir).as_posix())] = _file_sha256(simdutf_a)
    return dict(sorted(digests.items()))


def build_stamp_payload(
    sanitizers,
    current_digest,
    upstream_shas,
    adapters,
    archives_sha256=None,
    link_manifest_sha256="",
    fuzzer=False,
):
    payload = {
        "schema": BUILD_STAMP_SCHEMA,
        "sanitizers": bool(sanitizers),
        "fuzzer": bool(fuzzer),
        "sources_sha256": current_digest,
        "lockfile_sha256": _file_sha256(DEFAULT_LOCK_PATH),
        "manifest_sha256": _file_sha256(MANIFEST_PATH),
        "upstream_sha": dict(sorted(upstream_shas.items())),
        "adapters": list(adapters),
        "toolchain": {
            "cmake": _tool_version("cmake"),
            "clang": _tool_version("clang++") or _tool_version("clang"),
            "ld": _tool_version("ld"),
        },
        "platform": {
            "os": platform.system(),
            "arch": platform.machine(),
            "openssl": _tool_version("openssl"),
            "openssl_root_dir": os.environ.get("OPENSSL_ROOT_DIR", "").strip(),
            "sqlite3": _tool_version("sqlite3"),
        },
        "created_at": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }
    if archives_sha256 is not None:
        payload["archives_sha256"] = dict(sorted(archives_sha256.items()))
    if link_manifest_sha256:
        payload["link_manifest_sha256"] = link_manifest_sha256
    return payload


def write_link_manifest(build_dir, sanitizers=False):
    root = Path(build_dir).resolve()
    root.mkdir(parents=True, exist_ok=True)

    def _rel_or_abs(path):
        resolved = path.resolve()
        try:
            return resolved.relative_to(root).as_posix()
        except ValueError:
            return str(resolved)

    lines = [LINK_MANIFEST_HEADER]
    simdutf_a = _try_find_archive(root, "libsimdutf.a")
    for adapter_name, spec in ADAPTER_SPECS.items():
        adapter_a = _try_find_archive(root, spec["adapter_archive"])
        dep_as = [_try_find_archive(root, d) for d in spec["dep_archives"]]
        if adapter_a is None or any(d is None for d in dep_as):
            continue
        if "thread_system" in spec["repos"] and simdutf_a is not None and simdutf_a not in dep_as:
            dep_as.append(simdutf_a)
        lines.append(f"[adapter:{adapter_name}]")
        tag = "@force_load" if spec.get("override_weak", False) else "@archive"
        lines.append(f"{tag}:{_rel_or_abs(adapter_a)}")
        for dep_a in dep_as:
            if dep_a is not None:
                lines.append(f"@archive:{_rel_or_abs(dep_a)}")
        lines.extend(_adapter_system_link_args(spec))
        if sanitizers:
            lines.append("-fsanitize=address,undefined")

    manifest_path = root / LINK_MANIFEST_NAME
    tmp_path = root / f".{LINK_MANIFEST_NAME}.tmp"
    tmp_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    os.replace(tmp_path, manifest_path)
    return manifest_path


def _parse_link_manifest_sections(manifest_path, mismatches):
    text = manifest_path.read_text(encoding="utf-8")
    lines = text.splitlines()
    if not lines or lines[0].strip() != LINK_MANIFEST_HEADER:
        mismatches.append(f"invalid link manifest header in {manifest_path.name}")
        return {}
    sections = {}
    current = None
    for raw in lines[1:]:
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("[adapter:") and line.endswith("]"):
            current = line[len("[adapter:") : -1]
            sections.setdefault(current, [])
            continue
        if current is None:
            mismatches.append(f"manifest entry before [adapter:...] section in {manifest_path.name}: {line}")
            continue
        sections[current].append(line)
    return sections


def _resolve_manifest_archive_path(build_root, rel, mismatches):
    rel_p = Path(rel)
    if rel_p.is_absolute() or ".." in rel_p.parts:
        mismatches.append(f"unsafe relative archive path in link manifest: {rel}")
        return None
    resolved = (build_root / rel_p).resolve()
    try:
        resolved.relative_to(build_root)
    except ValueError:
        mismatches.append(f"archive path escapes build root: {rel}")
        return None
    if not resolved.is_file():
        mismatches.append(f"linked archive missing on disk: {rel}")
        return None
    return resolved


def verify_build_stamp(
    build_dir,
    lock_path=DEFAULT_LOCK_PATH,
    adapters=None,
    cache_dir=None,
    manifest_path=MANIFEST_PATH,
    expected_sanitizers=None,
    expected_fuzzer=False,
):
    """Verify build stamp provenance, lockfile pins, link manifest, and live on-disk archive hashes."""
    build_root = Path(build_dir).resolve()
    stamp_path = build_root / ".salus_build_stamp.json"
    link_manifest_path = build_root / LINK_MANIFEST_NAME
    mismatches = []
    report = {
        "ok": False,
        "build_dir": build_root.name,
        "adapters": [],
        "schema": "",
        "sanitizers": None,
        "fuzzer": False,
        "lockfile_sha256": "",
        "manifest_sha256": "",
        "sources_sha256": "",
        "link_manifest_sha256": "",
        "upstream_sha": {},
        "archives": [],
        "mismatches": mismatches,
    }
    if not stamp_path.is_file():
        mismatches.append("missing .salus_build_stamp.json")
        return report
    try:
        stamp = json.loads(stamp_path.read_text(encoding="utf-8"))
    except Exception as exc:
        mismatches.append(f"invalid .salus_build_stamp.json: {exc}")
        return report
    if not isinstance(stamp, dict):
        mismatches.append(".salus_build_stamp.json must be a JSON object")
        return report

    lock_doc = load_lockfile(lock_path)
    lock_repos = lock_doc.get("repositories", {})
    soup = lock_doc.get("transitive_soup", {}) if isinstance(lock_doc.get("transitive_soup"), dict) else {}

    schema = str(stamp.get("schema", ""))
    report["schema"] = schema
    report["sanitizers"] = stamp.get("sanitizers")
    report["fuzzer"] = bool(stamp.get("fuzzer", False))
    if schema != BUILD_STAMP_SCHEMA:
        mismatches.append(f"build stamp schema mismatch: expected {BUILD_STAMP_SCHEMA}, got {schema!r}")

    if expected_sanitizers is not None and stamp.get("sanitizers") is not bool(expected_sanitizers):
        mismatches.append(f"sanitizers mismatch: expected {bool(expected_sanitizers)}, got {stamp.get('sanitizers')!r}")
    if expected_fuzzer is not None and bool(stamp.get("fuzzer", False)) is not bool(expected_fuzzer):
        mismatches.append(f"fuzzer mismatch: expected {bool(expected_fuzzer)}, got {stamp.get('fuzzer')!r}")

    exp_lock_sha = _file_sha256(lock_path)
    got_lock_sha = str(stamp.get("lockfile_sha256", ""))
    report["lockfile_sha256"] = got_lock_sha
    if not exp_lock_sha or got_lock_sha != exp_lock_sha:
        mismatches.append(f"lockfile_sha256 mismatch: expected {exp_lock_sha}, got {got_lock_sha}")

    exp_man_sha = _file_sha256(manifest_path) if manifest_path is not None else ""
    got_man_sha = str(stamp.get("manifest_sha256", ""))
    report["manifest_sha256"] = got_man_sha
    if manifest_path is not None and (not exp_man_sha or got_man_sha != exp_man_sha):
        mismatches.append(f"manifest_sha256 mismatch: expected {exp_man_sha}, got {got_man_sha}")
    _check_manifest_lock_alignment(lock_repos, manifest_path, mismatches)

    exp_src_sha = _adapter_sources_digest()
    got_src_sha = str(stamp.get("sources_sha256", ""))
    report["sources_sha256"] = got_src_sha
    if got_src_sha != exp_src_sha:
        mismatches.append(f"sources_sha256 mismatch: expected {exp_src_sha}, got {got_src_sha}")

    stamp_adapters = stamp.get("adapters")
    if not isinstance(stamp_adapters, list) or not stamp_adapters:
        mismatches.append("build stamp missing non-empty adapters list")
        stamp_adapters = []
    req_adapters = expand_adapters(adapters) if adapters is not None else list(stamp_adapters)
    report["adapters"] = req_adapters
    for adapter_name in req_adapters:
        if adapter_name not in ADAPTER_SPECS:
            mismatches.append(f"unknown adapter in provenance check: {adapter_name}")
        elif adapter_name not in stamp_adapters:
            mismatches.append(f"adapter missing from build stamp: {adapter_name}")

    needed_repos = []
    for adapter_name in req_adapters:
        if adapter_name not in ADAPTER_SPECS:
            continue
        for repo_name in ADAPTER_SPECS[adapter_name]["repos"]:
            if repo_name not in needed_repos:
                needed_repos.append(repo_name)
    if "thread_system" in needed_repos and "simdutf" in soup:
        needed_repos.append("simdutf")

    stamp_upstream = stamp.get("upstream_sha")
    if not isinstance(stamp_upstream, dict):
        mismatches.append("build stamp missing upstream_sha mapping")
        stamp_upstream = {}
    verified_upstream = {}
    for repo_name in sorted(needed_repos):
        entry = soup.get(repo_name) if repo_name in soup else lock_repos.get(repo_name)
        exp_commit = entry.get("commit_sha", "") if isinstance(entry, dict) else ""
        got_commit = str(stamp_upstream.get(repo_name, ""))
        verified_upstream[repo_name] = got_commit
        if not exp_commit or got_commit != exp_commit:
            mismatches.append(f"upstream_sha mismatch for {repo_name}: expected {exp_commit}, got {got_commit}")
        if cache_dir is not None and isinstance(entry, dict):
            _verify_locked_checkout(repo_name, entry, cache_dir, mismatches, {})
    report["upstream_sha"] = verified_upstream

    if not link_manifest_path.is_file():
        mismatches.append(f"missing {LINK_MANIFEST_NAME}")
        return report
    live_lm_sha = _file_sha256(link_manifest_path)
    stamp_lm_sha = str(stamp.get("link_manifest_sha256", ""))
    report["link_manifest_sha256"] = live_lm_sha
    if not stamp_lm_sha or live_lm_sha != stamp_lm_sha:
        mismatches.append(f"link_manifest_sha256 mismatch: expected {stamp_lm_sha}, got {live_lm_sha}")

    sections = _parse_link_manifest_sections(link_manifest_path, mismatches)
    stamp_archives = stamp.get("archives_sha256")
    if not isinstance(stamp_archives, dict):
        mismatches.append("build stamp missing archives_sha256 mapping")
        stamp_archives = {}

    seen_archives = {}
    for adapter_name in req_adapters:
        if adapter_name not in sections:
            mismatches.append(f"{LINK_MANIFEST_NAME} missing [adapter:{adapter_name}] section")
            continue
        spec = ADAPTER_SPECS.get(adapter_name)
        expected_basenames = set()
        if spec:
            expected_basenames.add(Path(spec["adapter_archive"]).name)
            for dep in spec["dep_archives"]:
                expected_basenames.add(Path(dep).name)
            if "thread_system" in spec["repos"] and "simdutf" in soup:
                expected_basenames.add("libsimdutf.a")
        listed_basenames = set()
        for entry in sections[adapter_name]:
            if entry.startswith("@force_load:"):
                rel = entry[len("@force_load:") :]
            elif entry.startswith("@archive:"):
                rel = entry[len("@archive:") :]
            else:
                continue
            listed_basenames.add(Path(rel).name)
            resolved = _resolve_manifest_archive_path(build_root, rel, mismatches)
            if resolved is None:
                continue
            live_sha = _file_sha256(resolved)
            stamp_sha = str(stamp_archives.get(rel, ""))
            if not stamp_sha or live_sha != stamp_sha:
                mismatches.append(f"archive sha256 mismatch for {rel}: expected {stamp_sha or '<missing>'}, got {live_sha}")
            elif rel not in seen_archives:
                seen_archives[rel] = {
                    "path": rel,
                    "sha256": live_sha,
                    "bytes": resolved.stat().st_size,
                }
        for exp_base in sorted(expected_basenames):
            if exp_base not in listed_basenames:
                mismatches.append(f"{LINK_MANIFEST_NAME} [adapter:{adapter_name}] missing {exp_base}")

    report["archives"] = [seen_archives[k] for k in sorted(seen_archives)]
    report["ok"] = len(mismatches) == 0
    return report


def _cleanup_failed_build(build_dir, stamp_path, adapters):
    stamp_path.unlink(missing_ok=True)
    (Path(build_dir) / LINK_MANIFEST_NAME).unlink(missing_ok=True)
    for adapter_name in adapters:
        spec = ADAPTER_SPECS[adapter_name]
        archive = _try_find_archive(build_dir, spec["adapter_archive"])
        if archive is not None:
            archive.unlink(missing_ok=True)


def build_adapters(
    adapters,
    cache_dir,
    build_dir,
    resolved_repos,
    do_fetch=False,
    cached=False,
    sanitizers=False,
    fuzzer=False,
    pinned_shas=None,
):
    adapters = expand_adapters(adapters)
    needed_repos = []
    for adapter_name in adapters:
        if adapter_name not in ADAPTER_SPECS:
            raise RuntimeError(f"unknown adapter: {adapter_name} (available: {', '.join(sorted(ADAPTER_SPECS))})")
        for repo_name in ADAPTER_SPECS[adapter_name]["repos"]:
            if repo_name not in needed_repos:
                needed_repos.append(repo_name)

    build_dir = Path(build_dir)
    stamp_path = build_dir / ".salus_build_stamp.json"
    transitive_soup = load_transitive_soup(DEFAULT_LOCK_PATH)
    effective_pins = dict(pinned_shas) if pinned_shas is not None else None
    if effective_pins is not None and "thread_system" in needed_repos and "simdutf" in transitive_soup:
        simd_pin_sha = transitive_soup["simdutf"].get("commit_sha")
        if simd_pin_sha and "simdutf" not in effective_pins:
            effective_pins["simdutf"] = simd_pin_sha
    tracked_repos = list(needed_repos)
    if "thread_system" in needed_repos and (
        (Path(cache_dir) / "simdutf").exists() or (effective_pins is not None and "simdutf" in effective_pins)
    ):
        tracked_repos.append("simdutf")
    current_digest = _adapter_sources_digest()
    current_lock_sha = _file_sha256(DEFAULT_LOCK_PATH)
    current_manifest_sha = _file_sha256(MANIFEST_PATH)
    current_upstream = _collect_upstream_shas(cache_dir, tracked_repos)
    if cached and not do_fetch and build_dir.is_dir() and stamp_path.is_file():
        stamp_ok = False
        try:
            stamp = json.loads(stamp_path.read_text(encoding="utf-8"))
            stamp_upstream = stamp.get("upstream_sha", {})
            upstream_match = isinstance(stamp_upstream, dict) and all(
                stamp_upstream.get(r) == current_upstream.get(r)
                and bool(current_upstream.get(r))
                and (not effective_pins or not effective_pins.get(r) or current_upstream.get(r) == effective_pins.get(r))
                and not _is_worktree_dirty(Path(cache_dir) / r)
                for r in tracked_repos
            )
            stamp_platform = stamp.get("platform", {})
            openssl_match = isinstance(stamp_platform, dict) and (
                stamp_platform.get("openssl_root_dir", "") == os.environ.get("OPENSSL_ROOT_DIR", "").strip()
            )
            current_archives = _collect_built_archive_digests(adapters, build_dir)
            stamp_archives = stamp.get("archives_sha256")
            archives_match = isinstance(stamp_archives, dict) and all(
                stamp_archives.get(rel) == digest and bool(digest)
                for rel, digest in current_archives.items()
            )
            link_manifest_file = build_dir / LINK_MANIFEST_NAME
            link_manifest_match = (
                link_manifest_file.is_file()
                and stamp.get("link_manifest_sha256") == _file_sha256(link_manifest_file)
            )
            stamp_adapters = stamp.get("adapters")
            adapters_match = isinstance(stamp_adapters, list) and all(a in stamp_adapters for a in adapters)
            stamp_ok = (
                stamp.get("schema") == BUILD_STAMP_SCHEMA
                and stamp.get("sanitizers") is bool(sanitizers)
                and bool(stamp.get("fuzzer", False)) is bool(fuzzer)
                and adapters_match
                and stamp.get("sources_sha256") == current_digest
                and stamp.get("lockfile_sha256") == current_lock_sha
                and stamp.get("manifest_sha256") == current_manifest_sha
                and upstream_match
                and openssl_match
                and archives_match
                and link_manifest_match
            )
        except Exception:
            stamp_ok = False
        all_present = stamp_ok
        if all_present:
            for adapter_name in adapters:
                spec = ADAPTER_SPECS[adapter_name]
                if _try_find_archive(build_dir, spec["adapter_archive"]) is None:
                    all_present = False
                    break
                if any(_try_find_archive(build_dir, d) is None for d in spec["dep_archives"]):
                    all_present = False
                    break
        if all_present:
            built_archives, link_args = _collect_link_args(adapters, build_dir)
            if sanitizers:
                link_args.append("-fsanitize=address,undefined")
            return {
                "adapters": adapters,
                "cache_dir": str(Path(cache_dir).resolve()),
                "build_dir": str(build_dir.resolve()),
                "fetched": {},
                "cached": True,
                "sanitizers": sanitizers,
                "archives": built_archives,
                "link_args": link_args,
            }

    fetched = {}
    if do_fetch:
        for repo_name in needed_repos:
            pin = effective_pins.get(repo_name) if effective_pins else None
            fetched[repo_name] = fetch_repository(repo_name, resolved_repos[repo_name], cache_dir, pinned_sha=pin)
        if "thread_system" in needed_repos and "simdutf" in transitive_soup:
            ts_entry = transitive_soup["simdutf"]
            ts_info = {
                "repo": ts_entry["repo"],
                "effective_ref": ts_entry.get("ref", "v5.2.5"),
                "fallback_ref": ts_entry.get("ref", "v5.2.5"),
            }
            fetched["simdutf"] = fetch_repository("simdutf", ts_info, cache_dir, pinned_sha=ts_entry.get("commit_sha"))
    else:
        for repo_name in needed_repos:
            dest = Path(cache_dir) / repo_name
            pin = effective_pins.get(repo_name) if effective_pins else None
            if not dest.exists():
                fetched[repo_name] = fetch_repository(repo_name, resolved_repos[repo_name], cache_dir, pinned_sha=pin)
            else:
                if _is_worktree_dirty(dest):
                    raise RuntimeError(f"dirty working tree in {dest}")
                sha = _run(["git", "-C", str(dest), "rev-parse", "HEAD"], check=False).stdout.strip()
                if pin and sha != pin:
                    fetched[repo_name] = fetch_repository(repo_name, resolved_repos[repo_name], cache_dir, pinned_sha=pin)
                else:
                    fetched[repo_name] = {"name": repo_name, "path": str(dest), "commit_sha": sha}
        if "thread_system" in needed_repos and "simdutf" in transitive_soup:
            ts_entry = transitive_soup["simdutf"]
            ts_dest = Path(cache_dir) / "simdutf"
            ts_pin = ts_entry.get("commit_sha")
            ts_info = {
                "repo": ts_entry["repo"],
                "effective_ref": ts_entry.get("ref", "v5.2.5"),
                "fallback_ref": ts_entry.get("ref", "v5.2.5"),
            }
            if not ts_dest.exists():
                if effective_pins is not None:
                    fetched["simdutf"] = fetch_repository("simdutf", ts_info, cache_dir, pinned_sha=ts_pin)
            else:
                if _is_worktree_dirty(ts_dest):
                    raise RuntimeError(f"dirty working tree in {ts_dest}")
                sha = _run(["git", "-C", str(ts_dest), "rev-parse", "HEAD"], check=False).stdout.strip()
                if effective_pins is not None and ts_pin and sha != ts_pin:
                    fetched["simdutf"] = fetch_repository("simdutf", ts_info, cache_dir, pinned_sha=ts_pin)
                else:
                    fetched["simdutf"] = {"name": "simdutf", "path": str(ts_dest), "commit_sha": sha}

    build_dir.mkdir(parents=True, exist_ok=True)
    cmake_cmd = [
        "cmake",
        "-S",
        str(ROOT / "runtime/adapters"),
        "-B",
        str(build_dir),
        f"-DSALUS_KCENON_SRC_DIR={Path(cache_dir).resolve()}",
        "-DCMAKE_BUILD_TYPE=RelWithDebInfo" if (sanitizers or fuzzer) else "-DCMAKE_BUILD_TYPE=Release",
        f"-DSALUS_ENABLE_SANITIZERS={'ON' if sanitizers else 'OFF'}",
        f"-DSALUS_ENABLE_FUZZER={'ON' if fuzzer else 'OFF'}",
    ]
    # Ubuntu 24.04 Clang 18 + libstdc++-13 lacks C++23 std::expected needed by pacs_bridge;
    # keep host g++ for pacs adapter builds while using Clang for libFuzzer coverage elsewhere.
    if fuzzer and "pacs" not in adapters:
        clang_c = shutil.which("clang")
        clang_cxx = shutil.which("clang++")
        if clang_c and clang_cxx:
            cmake_cmd.extend([f"-DCMAKE_C_COMPILER={clang_c}", f"-DCMAKE_CXX_COMPILER={clang_cxx}"])
    if shutil.which("ninja"):
        cmake_cmd.extend(["-G", "Ninja"])
    env_openssl = os.environ.get("OPENSSL_ROOT_DIR", "").strip()
    if env_openssl:
        cmake_cmd.append(f"-DOPENSSL_ROOT_DIR={env_openssl}")
    for adapter_name in adapters:
        opt = ADAPTER_SPECS[adapter_name]["cmake_option"]
        cmake_cmd.append(f"-D{opt}=ON")

    # Invalidate any previous stamp before configuring/building so failures never leave stale stamps.
    stamp_path.unlink(missing_ok=True)
    try:
        cfg = _run(cmake_cmd, check=False)
        if cfg.returncode != 0:
            raise RuntimeError(f"cmake configure failed:\n{cfg.stdout}\n{cfg.stderr}")

        targets = [ADAPTER_SPECS[a]["target"] for a in adapters]
        bld_cmd = ["cmake", "--build", str(build_dir), "--target", *targets]
        bld = _run(bld_cmd, check=False)
        if bld.returncode != 0:
            raise RuntimeError(f"cmake build failed:\n{bld.stdout}\n{bld.stderr}")
    except Exception:
        _cleanup_failed_build(build_dir, stamp_path, adapters)
        raise

    upstream_shas = {name: info.get("commit_sha", "") for name, info in fetched.items()}
    link_manifest_path = write_link_manifest(build_dir, sanitizers=sanitizers)
    archives_sha = _collect_built_archive_digests(adapters, build_dir)
    stamp_doc = build_stamp_payload(
        sanitizers,
        current_digest,
        upstream_shas,
        adapters,
        archives_sha256=archives_sha,
        link_manifest_sha256=_file_sha256(link_manifest_path),
        fuzzer=fuzzer,
    )
    stamp_path.write_text(json.dumps(stamp_doc, indent=2) + "\n", encoding="utf-8")
    built_archives, link_args = _collect_link_args(adapters, build_dir)
    if sanitizers:
        link_args.append("-fsanitize=address,undefined")
    return {
        "adapters": adapters,
        "cache_dir": str(Path(cache_dir).resolve()),
        "build_dir": str(build_dir.resolve()),
        "fetched": fetched,
        "cached": False,
        "sanitizers": sanitizers,
        "fuzzer": fuzzer,
        "archives": built_archives,
        "link_args": link_args,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description="Resolve, fetch, and build kcenon runtime adapters.")
    parser.add_argument("--manifest", default=str(MANIFEST_PATH), help="Path to kcenon_ecosystem.json")
    parser.add_argument("--ref", default=None, help="Override git ref for all repositories (e.g. main, develop, tag)")
    parser.add_argument("--release", action="store_true", help="Resolve using each repository's release_ref (main)")
    parser.add_argument("--repo", action="append", default=None, help="Filter or select repository name(s)")
    parser.add_argument("--adapter", action="append", default=None, help="Adapter domain(s) to build (e.g. pool)")
    parser.add_argument("--fetch", action="store_true", help="Fetch selected repositories into --cache-dir")
    parser.add_argument("--build", action="store_true", help="Build selected --adapter static libraries via CMake")
    parser.add_argument("--lock", nargs="?", const=str(DEFAULT_LOCK_PATH), default=None,
                        help="Write pinned commit SHAs to kcenon.lock.json")
    parser.add_argument("--verify-lock", nargs="?", const=str(DEFAULT_LOCK_PATH), default=None,
                        help="Verify local checkouts match kcenon.lock.json")
    parser.add_argument("--verify-build-stamp", nargs="?", const="__USE_BUILD_DIR__", default=None,
                        help="Verify build stamp, link manifest, and archive digests match kcenon.lock.json")
    parser.add_argument("--use-lock", default=None, help="Pin fetch to exact commit SHAs from kcenon.lock.json")
    parser.add_argument("--cached", action="store_true", help="Reuse already-built static archives when present")
    parser.add_argument("--sanitizers", action="store_true", help="Build adapters with ASan and UBSan instrumentation")
    parser.add_argument("--fuzzer", action="store_true", help="Build adapters with libFuzzer coverage instrumentation")
    parser.add_argument("--emit-link-args", action="store_true", help="Print resolved linker flags one per line (with --build)")
    parser.add_argument("--cache-dir", default=str(DEFAULT_CACHE_DIR), help="Directory for kcenon repo checkouts")
    parser.add_argument("--build-dir", default=str(DEFAULT_BUILD_DIR), help="CMake build directory")
    args = parser.parse_args(argv)

    manifest = load_manifest(args.manifest)
    resolved = resolve_repositories(manifest, ref_override=args.ref, use_release_ref=args.release)

    if args.lock:
        doc = write_lockfile(args.lock, manifest, resolved, args.cache_dir, do_fetch=args.fetch)
        print(json.dumps(doc, indent=2))
        return 0

    if args.verify_lock:
        ok, verified, mismatches = verify_lockfile(args.verify_lock, args.cache_dir)
        print(json.dumps({"ok": ok, "verified": verified, "mismatches": mismatches}, indent=2))
        return 0 if ok else 1

    if args.verify_build_stamp:
        target_build_dir = args.build_dir if args.verify_build_stamp == "__USE_BUILD_DIR__" else args.verify_build_stamp
        lock_target = args.use_lock or DEFAULT_LOCK_PATH
        sel_adapters = expand_adapters(args.adapter) if args.adapter else None
        report = verify_build_stamp(
            target_build_dir,
            lock_path=lock_target,
            adapters=sel_adapters,
            manifest_path=args.manifest,
            expected_sanitizers=bool(args.sanitizers),
            expected_fuzzer=bool(args.fuzzer),
        )
        print(json.dumps(report, indent=2))
        return 0 if report["ok"] else 1

    pinned = {}
    if args.use_lock:
        lock_doc = load_lockfile(args.use_lock)
        for name, entry in lock_doc.get("repositories", {}).items():
            pinned[name] = entry.get("commit_sha")

    if args.build:
        adapters = expand_adapters(args.adapter)
        result = build_adapters(
            adapters,
            args.cache_dir,
            args.build_dir,
            resolved,
            do_fetch=args.fetch,
            cached=args.cached,
            sanitizers=args.sanitizers,
            fuzzer=args.fuzzer,
            pinned_shas=pinned or None,
        )
        if args.emit_link_args:
            for flag in result["link_args"]:
                print(flag)
        else:
            print(json.dumps(result, indent=2))
        return 0

    if args.fetch:
        transitive_soup = load_transitive_soup(args.use_lock or DEFAULT_LOCK_PATH)
        repo_names = args.repo or [*resolved.keys(), *sorted(transitive_soup.keys())]
        out = {}
        for name in repo_names:
            if name in resolved:
                out[name] = fetch_repository(name, resolved[name], args.cache_dir, pinned_sha=pinned.get(name))
            elif name in transitive_soup:
                ts_entry = transitive_soup[name]
                ts_info = {
                    "repo": ts_entry["repo"],
                    "effective_ref": ts_entry.get("ref", "v5.2.5"),
                    "fallback_ref": ts_entry.get("ref", "v5.2.5"),
                }
                out[name] = fetch_repository(name, ts_info, args.cache_dir, pinned_sha=ts_entry.get("commit_sha"))
            else:
                print(f"unknown kcenon repository: {name}", file=sys.stderr)
                return 2
        print(json.dumps(out, indent=2))
        return 0

    if args.repo:
        filtered = {}
        for name in args.repo:
            if name not in resolved:
                print(f"unknown kcenon repository: {name}", file=sys.stderr)
                return 2
            filtered[name] = resolved[name]
        resolved = filtered

    print(json.dumps({
        "default_ref": manifest.get("default_ref"),
        "release_ref": manifest.get("release_ref"),
        "override_env": manifest.get("override_env"),
        "repositories": resolved,
    }, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
