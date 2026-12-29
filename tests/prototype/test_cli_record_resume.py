"""Salus prototype CLI regression suite (test_cli_record_resume)."""
import hashlib
import itertools
import json
import operator
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from contextlib import contextmanager
from fractions import Fraction
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent / "support"))
import cli_test_harness  # noqa: E402
from cli_test_harness import (  # noqa: E402
    BINARY,
    FIXTURE_KEY,
    GUARDS,
    LINKED_ORDER,
    RECORDING_CASES,
    ROOT,
    SANITIZE_NATIVE_REPL,
    EditorChannel,
    PrototypeCLIBase,
    dynamic_asan_runtime,
    invoke,
    linked_digest,
    linked_sources,
    program,
    record_field,
    record_payload,
    revision_tail,
    run_cli_unittest,
    sha_hex,
)


class PrototypeCLIRecordResume(PrototypeCLIBase):

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_authenticated_source_store_binds_recording_without_reloads_and_supports_prune(self):
        state = self.key_state()
        original = program("io::println(7);").encode()
        self.source.write_bytes(original)
        store = self.source.with_name("authenticated store")
        store.mkdir()
        (store / ".salus-auth-init-0123456789abcdef").write_bytes(b"interrupted initialization")
        record = self.source.with_suffix(".salrec")
        made = self.recorded("debug", "--record", record, "--keep-sources", store, "--authenticate-sources",
                             self.source, stdin=b"c\n", state=state)
        self.assertEqual((made.returncode, made.stdout), (0, b"7\n"), made.stderr)
        marker_path = store / ".salus-source-auth"
        marker = marker_path.read_bytes()
        digest = hashlib.sha256(original).hexdigest()
        object_path = store / digest
        blob = object_path.read_bytes()
        key = hashlib.blake2b(b"salus-source-auth-key-v1", key=FIXTURE_KEY, digest_size=32).digest()
        self.assertEqual(len(marker), 72)
        self.assertEqual(marker[:8], b"SALSAU01")
        self.assertEqual(marker[40:], hashlib.blake2b(marker[:40], key=key, digest_size=32).digest())
        self.assertEqual(blob, b"SALSB001" + hashlib.blake2b(b"SALSB001" + marker[8:40] + digest.encode(),
                                                           key=key, digest_size=32).digest() + original)
        _, unseal = self.aead()
        self.assertEqual(unseal(record)[1][-40:], b"SALST001" + marker[8:40])
        info = self.recorded("replay", record, "--info", "--debug-sources", "1", "--summary", state=state)
        self.assertTrue(json.loads(info.stdout)["authenticatedSources"])
        required = self.recorded("replay", record, state=state)
        self.assertEqual(required.returncode, 2)
        self.assertIn(b"requires its authenticated source store", required.stderr)

        self.source.write_text(program("io::println(99);"))
        extra_record = self.source.with_name("extra.salrec")
        extra = self.recorded("debug", "--record", extra_record, "--keep-sources", store, self.source,
                              stdin=b"c\n", state=state)
        self.assertEqual((extra.returncode, extra.stdout), (0, b"99\n"), extra.stderr)
        self.assertEqual(unseal(extra_record)[1][-40:], b"SALST001" + marker[8:40])
        extra_digest = hashlib.sha256(self.source.read_bytes()).hexdigest()
        self.source.unlink()
        clone = self.source.with_name("clone")
        shutil.copytree(store, clone)
        for directory in (store, clone):
            again = self.recorded("replay", record, "--sources-from", directory, "--require-source-auth", state=state)
            self.assertEqual((again.returncode, again.stdout, again.stderr), (0, b"7\n", b""))
        report = self.sources_report(store, record, state=state)
        self.assertEqual((report["authenticated"], report["recordings"], report["unneeded"]),
                         (True, [{"needed": 1, "missing": []}], [extra_digest]))
        self.assertTrue((store / extra_digest).exists())
        pruned = self.sources_report(store, record, prune=True, state=state)
        self.assertEqual(pruned["removed"], [extra_digest])
        self.assertEqual((marker_path.read_bytes(), object_path.read_bytes()), (marker, blob))

        # 작업 트리에 유효한 해시의 소스가 있어도 보존한 원문이 없거나 인증되지 않았다면 대신 쓸 수 없다.
        self.source.write_bytes(original)
        for bad_blob in (original, blob[:8] + bytes([blob[8] ^ 1]) + blob[9:], blob[:-1] + b"?"):
            object_path.write_bytes(bad_blob)
            denied = self.recorded("replay", record, "--sources-from", store, state=state)
            self.assertEqual((denied.returncode, denied.stdout), (2, b""))
            self.assertIn(b"object authentication failed", denied.stderr)
            self.assertEqual(self.sources_report(store, record, state=state)["recordings"],
                             [{"needed": 1, "missing": [digest]}])
        object_path.write_bytes(blob)
        for bad_marker in (None, marker[:-1], marker[:-1] + bytes([marker[-1] ^ 1])):
            if bad_marker is None:
                marker_path.unlink()
            else:
                marker_path.write_bytes(bad_marker)
            denied = self.recorded("replay", record, "--sources-from", store, state=state)
            prune = self.sources_run(store, record, prune=True, state=state)
            for result in (denied, prune):
                self.assertEqual((result.returncode, result.stdout), (2, b""))
                self.assertRegex(result.stderr, rb"authenticat(?:ion|ed)")
            self.assertEqual(object_path.read_bytes(), blob)

        other = self.source.with_name("different store")
        other_record = self.source.with_name("different.salrec")
        made = self.recorded("debug", "--record", other_record, "--keep-sources", other, "--authenticate-sources",
                             self.source, stdin=b"c\n", state=state)
        self.assertEqual(made.returncode, 0, made.stderr)
        denied = self.recorded("replay", record, "--sources-from", other, state=state)
        self.assertIn(b"source store does not match the recording", denied.stderr)
        self.assertEqual(denied.returncode, 2)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_authenticated_source_store_resumed_record_pins_new_store_and_retains_old_and_new_revisions(self):
        state = self.key_state()
        self.write(self.SOLO)
        first = self.source.read_bytes()
        next_source = first.replace(b"n + 1", b"n * 10")
        parent, new = (self.source.with_name(name + ".salrec") for name in ("parent", "new"))
        old_store, new_store = (self.source.with_name(name + " store") for name in ("old", "new"))
        with self.live_debugger("--record", parent, "--keep-sources", old_store, "--authenticate-sources",
                                state=state) as (child, prompt):
            prompt("b 10")
            prompt("c")
            child.communicate(b"q\n", timeout=10)
        self.assertEqual(child.returncode, 0)
        with self.live_debugger("--sources-from", old_store, "--record", new, "--keep-sources", new_store,
                                replay=parent, state=state) as (child, prompt):
            self.assertIn("[end of recording]", prompt("c"))
            prompt("resume")
            self.source.write_bytes(next_source)
            self.assertIn("(revision 2)", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"30\n"), err)
        _, unseal = self.aead()
        self.assertNotEqual(unseal(parent)[1][-32:], unseal(new)[1][-32:])
        self.assertEqual(set(self.sources_report(new_store, new, state=state)["unneeded"]), set())
        self.source.unlink()
        replayed = self.recorded("replay", new, "--sources-from", new_store, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout), (0, out), replayed.stderr)
        refused = self.recorded("replay", new, "--sources-from", old_store, state=state)
        self.assertEqual(refused.returncode, 2)
        self.assertIn(b"source store does not match the recording", refused.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_authenticated_source_store_never_publishes_a_recording_with_missing_objects(self):
        state = self.key_state()
        self.write(self.SOLO)
        record, store = self.source.with_suffix(".salrec"), self.source.with_name("kept")
        with self.live_debugger("--record", record, "--keep-sources", store, "--authenticate-sources",
                                state=state) as (child, _):
            (store / hashlib.sha256(self.source.read_bytes()).hexdigest()).unlink()
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual(child.returncode, 2, (out, err))
        self.assertIn(b"source store object is missing", err)
        self.assertFalse(record.exists())
        # 인증을 요구했을 때 평문 저장소는 건드리지 않는다.
        legacy = self.source.with_name("legacy")
        legacy.mkdir()
        (legacy / "anything").touch()
        refused = self.recorded("debug", "--record", record, "--keep-sources", legacy, "--authenticate-sources",
                                self.source, stdin=b"c\n", state=state)
        self.assertEqual((refused.returncode, refused.stdout), (2, b""))
        self.assertIn(b"empty directory", refused.stderr)
        self.assertEqual([entry.name for entry in legacy.iterdir()], ["anything"])
        self.assertEqual(self.recorded("debug", "--record", record, "--keep-sources", legacy, self.source,
                                       stdin=b"c\n", state=state).returncode, 0)
        preview = self.recorded("sources", legacy, "--keep", record, "--require-source-auth", state=state)
        self.assertEqual((preview.returncode, preview.stdout), (2, b""))
        self.assertIn(b"authenticated source store marker is missing", preview.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_authenticated_source_store_reports_panic_before_retention_failure(self):
        state = self.key_state()
        self.write(program("assert(false);"))
        record, store = self.source.with_suffix(".salrec"), self.source.with_name("kept")
        with self.live_debugger("--record", record, "--keep-sources", store, "--authenticate-sources",
                                state=state) as (child, _):
            (store / hashlib.sha256(self.source.read_bytes()).hexdigest()).unlink()
            out, err = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out, record.exists()), (2, b"", False), err)
        self.assertIn(b"[E_RUNTIME]", err)
        self.assertLess(err.index(b"[E_RUNTIME]"), err.index(b"source store object is missing"))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_sources_prune_refuses_overlapping_writers_even_through_store_aliases(self):
        state = self.key_state()
        self.write(self.SOLO)
        baseline = self.source.with_name("baseline.salrec")
        root = self.source.parent / "stores"
        root.mkdir()
        kept = root / "revisions"
        saved = self.recorded("debug", "--record", baseline, "--keep-sources", kept, self.source, stdin=b"c\n", state=state)
        self.assertEqual(saved.returncode, 0, saved.stderr)
        parent_alias = self.source.parent / "alias"
        parent_alias.symlink_to(root, target_is_directory=True)
        alias = parent_alias / kept.name
        source_a, source_b = (self.source.with_name(f"{name}.sal") for name in ("a", "b"))
        record_a, record_b = (self.source.with_name(f"{name}.salrec") for name in ("a", "b"))
        source_a.write_text(self.SOLO + "\n// Writer A\n", encoding="utf-8")
        source_b.write_text(self.SOLO + "\n// Writer B\n", encoding="utf-8")
        digests = [sha_hex(src.read_bytes()).decode() for src in (source_a, source_b)]
        busy = (2, b"", b"salus: source store is busy; retry after recording or pruning finishes\n")
        with self.live_debugger("--record", record_a, "--keep-sources", kept, program=source_a, state=state) as (a, _):
            with self.live_debugger("--record", record_b, "--keep-sources", alias, program=source_b, state=state) as (b, _):
                both = self.store_entries(kept)
                for spelling in (kept, str(alias) + "/"):
                    refused = self.sources_run(spelling, baseline, prune=True, state=state)
                    self.assertEqual((refused.returncode, refused.stdout, refused.stderr), busy)
                preview = self.sources_report(alias, baseline, state=state)
                self.assertEqual(preview["unneeded"], sorted(digests))
                self.assertEqual(self.store_entries(kept), both)
                a.kill()
                a.communicate(timeout=10)
                self.assertFalse(record_a.exists())
                refused = self.sources_run(kept, baseline, prune=True, state=state)
                self.assertEqual((refused.returncode, refused.stdout, refused.stderr), busy)
                self.assertEqual(self.store_entries(kept), both)
                out, err = b.communicate(b"c\n", timeout=10)
                self.assertEqual((b.returncode, out), (0, b"6\n"), err)
        self.assertEqual(self.sources_report(alias, baseline, record_b, prune=True, state=state)["removed"], digests[:1])
        self.assertEqual(set(os.listdir(kept)), {sha_hex(self.source.read_bytes()).decode(), digests[1]})

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_sources_prune_refuses_resumed_writers_after_retaining_the_prefix(self):
        state = self.key_state()
        self.write(self.SOLO)
        parent = self.source.with_name("parent.salrec")
        stopped = self.recorded("debug", "--record", parent, self.source, stdin=b"b 3\nc\nq\n", state=state)
        self.assertEqual(stopped.returncode, 0, stopped.stderr)
        kept = self.source.parent / "resumed kept"
        kept.mkdir()
        next_record = self.source.with_name("next.salrec")
        initial = self.source.read_bytes()
        edited = initial.replace(b"n + 1", b"n * 10")
        with self.live_debugger("--record", next_record, "--keep-sources", kept, replay=parent, state=state) as (child, prompt):
            self.assertIn("[end of recording]", prompt("c"))
            self.assertEqual(self.sources_report(kept, parent, prune=True, state=state)["removed"], [])
            self.assertIn("[resumed]", prompt("resume"))
            self.source.write_bytes(edited)
            self.assertIn("(revision 2)", prompt("reload"))
            self.assertEqual({file.read_bytes() for file in kept.iterdir()}, {initial, edited})
            refused = self.sources_run(kept, parent, prune=True, state=state)
            self.assertEqual((refused.returncode, refused.stdout), (2, b""), refused.stderr)
            self.assertIn(b"source store is busy", refused.stderr)
            self.assertEqual({file.read_bytes() for file in kept.iterdir()}, {initial, edited})
            self.assertEqual(self.sources_report(kept, parent, state=state)["unneeded"], [sha_hex(edited).decode()])
            out, err = child.communicate(b"c\n", timeout=10)
            self.assertEqual((child.returncode, out), (0, b"31\n"), err)
        self.assertEqual(self.sources_report(kept, next_record, prune=True, state=state)["removed"], [])
        self.source.unlink()
        replayed = self.recorded("replay", next_record, "--sources-from", kept, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout), (0, b"31\n"), replayed.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_sources_prune_keeps_every_revision_of_the_kept_recordings_and_removes_only_the_rest(self):
        state = self.key_state()
        kept = self.source.parent / "shared kept"
        # 두 v2 여러 판 기록은 ward 파일의 모든 판을 함께 쓰고 시작 소스만 다르다. v1 여러 판 기록은 따로다.
        first, second = self.usage_twins("first"), self.usage_twins("second")
        (second / "src/app.sal").write_text(self.USAGE_APP + "\n")
        files = lambda root: [root / "src" / name for name in ("app.sal", "ward/left.sal", "ward/right.sal")]
        opening = {root: [path.read_bytes() for path in files(root)] for root in (first, second)}
        one, two = self.source.with_name("first.salrec"), self.source.with_name("second.salrec")
        self.usage_session(first, one, state, kept)
        self.usage_session(second, two, state, kept)
        edited = [path.read_bytes() for path in files(first)][1:]
        self.write(self.SOLO)
        solo = self.source.read_bytes()
        solo_edited = solo.replace(b"n + 1", b"n * 10")
        three = self.source.with_name("solo.salrec")
        code, out, err = self.solo_session(three, kept, state, [("b 10", None), ("c", None), ("c", None),
                                                                ("reload", solo_edited.decode()), ("d 10\nc", None)])
        self.assertEqual((code, out), (0, b"31\n"), err)
        digest = lambda text: sha_hex(text).decode()
        need_one = sorted({digest(text) for text in opening[first] + edited})
        need_two = sorted({digest(text) for text in opening[second] + edited})
        need_three = sorted({digest(solo), digest(solo_edited)})
        before = self.store_of(kept)
        self.assertEqual(sorted(before), sorted(set(need_one) | set(need_two) | set(need_three)))
        self.assertEqual((len(need_one), len(before)), (5, 8))
        # 원래 경로의 소스를 치워도 저장소로 재생한다. 정리 뒤 남긴 기록의 재생은 이 결과와 같아야 한다.
        expected = self.replay_without(one, kept, first, state=state)
        self.assertEqual(expected[0], (0, b"2\n2\n20\n200\n", b""))
        self.assertEqual(self.replay_without(three, kept, self.source, state=state)[0], (0, b"31\n", b""))
        # 셋을 모두 남기면 지울 것이 없다. 둘을 남기면 v1 기록만 쓰던 두 원문이 후보다. 보고는 저장소를 바꾸지 않는다(I4).
        everything = self.sources_report(kept, one, two, three, state=state)
        self.assertEqual(everything, {"recordings": [{"needed": 5, "missing": []}, {"needed": 5, "missing": []},
                                                     {"needed": 2, "missing": []}],
                                      "stored": 8, "unneeded": [], "ignored": []})
        both = self.sources_report(kept, two, one, state=state)
        self.assertEqual(both, {"recordings": [{"needed": 5, "missing": []}, {"needed": 5, "missing": []}], "stored": 8,
                                "unneeded": need_three, "ignored": []})
        candidates = sorted((set(need_two) - set(need_one)) | set(need_three))
        report = self.sources_report(kept, one, state=state)
        self.assertEqual(report, {"recordings": [{"needed": 5, "missing": []}], "stored": 8, "unneeded": candidates,
                                  "ignored": []})
        self.assertEqual(self.store_of(kept), before)
        # 정리는 보고한 후보를 정확히 지우고(I5), 남긴 기록의 모든 판은 바이트가 같으며(I2) 재생도 같다. 다시 하면 지울 것이 없다.
        pruned = self.sources_report(kept, one, prune=True, state=state)
        self.assertEqual(pruned, dict(report, removed=candidates))
        self.assertEqual(self.store_of(kept), {name: before[name] for name in need_one})
        self.assertEqual(self.sources_report(kept, one, prune=True, state=state),
                         {"recordings": [{"needed": 5, "missing": []}], "stored": 5, "unneeded": [], "ignored": [],
                          "removed": []})
        self.assertEqual(self.store_of(kept), {name: before[name] for name in need_one})
        self.assertEqual(self.replay_without(one, kept, first, state=state), expected)
        # 남기지 않은 기록이 쓰던 원문은 이제 없다고 보고한다(I5).
        self.assertEqual(self.sources_report(kept, two, three, state=state)["recordings"],
                         [{"needed": 5, "missing": sorted(set(need_two) - set(need_one))},
                          {"needed": 2, "missing": need_three}])
        self.assertEqual(self.replay_without(two, kept, second, state=state)[0],
                         (2, b"", b"salus: replay source for revision 1, file 0 is neither at its path nor in the "
                                  b"--sources-from directory\n"))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_sources_counts_revision_one_of_every_kind_of_recording_and_prunes_around_them(self):
        state = self.key_state()
        kept = self.source.parent / "kinds kept"
        self.write(self.SOLO)
        solo = self.source.read_bytes()
        digest = lambda text: sha_hex(text).decode()
        root = self.source.parent
        # v1: run --record(저장소 없음), 끝난 자리를 담은 중단 기록(정지에서 q), 그 기록을 이어 간 새 기록(완주).
        plain, stop, resumed = (root / f"{name}.salrec" for name in ("plain", "stop", "resumed"))
        self.assertEqual(self.recorded("run", "--record", plain, self.source, state=state).returncode, 0)
        session = self.recorded("debug", "--record", stop, "--keep-sources", kept, self.source, stdin=b"b 10\nc\nq\n",
                                state=state)
        self.assertEqual(session.returncode, 0, session.stderr)
        run = self.resumed_record(stop, resumed, state=state)
        self.assertEqual((run.returncode, run.stdout), (0, b"6\n"), run.stderr)
        # v2: 판 2를 적용한 뒤 그 정지에서 q로 끝낸 여러 판 중단 기록이다.
        tree = self.usage_twins("stopped")
        left = tree / "src/ward/left.sal"
        opening = [(tree / "src" / name).read_bytes() for name in ("app.sal", "ward/left.sal", "ward/right.sal")]
        cut = root / "cut.salrec"
        with self.live_debugger("--record", cut, "--keep-sources", kept, program=tree / "twins.salproj",
                                state=state) as (child, prompt):
            prompt("b 1:5")
            self.assertIn("[breakpoint] ward.left::twice", prompt("c"))
            left.write_bytes(left.read_bytes().replace(b"n + n", b"n * 10"))
            self.assertIn("(revision 2)", prompt("reload"))
            child.communicate(b"q\n", timeout=10)
        self.assertEqual(child.returncode, 0)
        revised = left.read_bytes()
        kinds = [json.loads(self.recorded("replay", record, "--info", state=state).stdout)
                 for record in (plain, stop, resumed, cut)]
        self.assertEqual([(info["version"], "end" in info, info.get("sourcesFrom")) for info in kinds],
                         [(1, False, None), (1, True, None), (1, False, None), (2, True, True)])
        # 남기지 않을 기록의 원문 하나다.
        other = root / "other.sal"
        other.write_bytes(solo.replace(b"n + 1", b"n + 2"))
        spare = root / "spare.salrec"
        self.assertEqual(self.recorded("debug", "--record", spare, "--keep-sources", kept, other, stdin=b"c\n",
                                       state=state).returncode, 0)
        need_cut = sorted({digest(text) for text in opening + [revised]})
        before = self.store_of(kept)
        self.assertEqual(sorted(before), sorted({digest(solo), digest(other.read_bytes())} | set(need_cut)))
        # 여러 판이 아닌 기록도 판 1의 해시를 필요한 것으로 본다. 저장소가 없던 run --record 기록도 같은 원문을 쓴다.
        empty = root / "empty kept"
        empty.mkdir()
        self.assertEqual(self.sources_report(empty, plain, cut, state=state),
                         {"recordings": [{"needed": 1, "missing": [digest(solo)]}, {"needed": 4, "missing": need_cut}],
                          "stored": 0, "unneeded": [], "ignored": []})
        expected = {"recordings": [{"needed": 1, "missing": []}] * 3 + [{"needed": 4, "missing": []}], "stored": 6,
                    "unneeded": [digest(other.read_bytes())], "ignored": []}
        self.assertEqual(self.sources_report(kept, plain, stop, resumed, cut, state=state), expected)
        self.assertEqual(self.store_of(kept), before)
        replays = [self.replay_without(cut, kept, tree, state=state),
                   [(r.returncode, r.stdout, r.stderr) for r in (self.recorded("replay", stop, state=state),
                                                                 self.recorded("replay", resumed, state=state))]]
        self.assertEqual(replays[1][1], (0, b"6\n", b""))
        self.assertEqual(self.sources_report(kept, plain, stop, resumed, cut, prune=True, state=state),
                         dict(expected, removed=expected["unneeded"]))
        self.assertEqual(self.store_of(kept), {name: text for name, text in before.items() if name != digest(other.read_bytes())})
        self.assertEqual([self.replay_without(cut, kept, tree, state=state),
                          [(r.returncode, r.stdout, r.stderr) for r in (self.recorded("replay", stop, state=state),
                                                                        self.recorded("replay", resumed, state=state))]],
                         replays)
        # 중단 기록 하나만 남기면 v2 여러 판 기록의 원문이 모두 후보다.
        only = self.sources_report(kept, stop, state=state)
        self.assertEqual(only["unneeded"], need_cut)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_sources_leaves_unknown_entries_and_removes_nothing_when_a_recording_cannot_be_read(self):
        state = self.key_state()
        kept = self.source.parent / "odd kept"
        self.write(self.SOLO)
        solo = self.source.read_bytes()
        record = self.source.with_name("solo-run.salrec")
        done = self.recorded("debug", "--record", record, "--keep-sources", kept, self.source, stdin=b"c\n", state=state)
        self.assertEqual(done.returncode, 0, done.stderr)
        other = self.source.with_name("other.sal")
        other.write_bytes(solo.replace(b"n + 1", b"n + 2"))
        spare_record = self.source.with_name("spare.salrec")
        self.assertEqual(self.recorded("debug", "--record", spare_record, "--keep-sources", kept, other, stdin=b"c\n",
                                       state=state).returncode, 0)
        digest = lambda text: sha_hex(text).decode()
        spare = digest(other.read_bytes())
        # 이 저장소가 만든 것이 아닌 항목들이다. 해시 이름의 디렉터리·링크(따르면 이름과 같은 내용이다)·FIFO, 내용과 이름이
        # 다른 파일, 해시가 아닌 이름(세션의 임시 이름, 출력할 수 없는 바이트 포함)이다.
        target = self.source.with_name("linked")
        target.write_bytes(b"linked")
        (kept / digest(b"dir")).mkdir()
        (kept / digest(b"dir") / "inside").write_bytes(b"inside")
        os.symlink(target, kept / digest(b"linked"))
        os.mkfifo(kept / digest(b"fifo"))
        (kept / digest(b"elsewhere")).write_bytes(b"not elsewhere")
        (kept / "notes.txt").write_bytes(b"notes")
        (kept / ".salus-src-0123456789abcdef").write_bytes(b"partial")
        odd = b"caf\xc3\xa9\x01"
        with open(os.path.join(os.fsencode(kept), odd), "wb") as handle: handle.write(b"odd")
        reasons = {os.fsencode(digest(b"dir")): "directory", os.fsencode(digest(b"linked")): "link",
                   os.fsencode(digest(b"fifo")): "special", os.fsencode(digest(b"elsewhere")): "content",
                   b"notes.txt": "name", b".salus-src-0123456789abcdef": "name", odd: "name"}
        ignored = [{"nameHex": name.hex(), "reason": reasons[name]} if name == odd else
                   {"name": name.decode(), "reason": reasons[name]} for name in sorted(reasons)]
        before = self.store_entries(kept)
        expected = {"recordings": [{"needed": 1, "missing": []}], "stored": 2, "unneeded": [spare], "ignored": ignored}
        self.assertEqual(self.sources_report(kept, record, state=state), expected)
        self.assertEqual(self.store_entries(kept), before)
        # 읽을 수 없는 기록(키 없음, 손상, 모르는 형식, 없는 파일)이 하나라도 있으면 저장소를 열지 않고 아무것도 지우지 않는다.
        corrupt, unknown = self.source.with_name("corrupt.salrec"), self.source.with_name("unknown.salrec")
        sealed = record.read_bytes()
        corrupt.write_bytes(sealed[:-1] + bytes([sealed[-1] ^ 1]))
        unknown.write_bytes(b"SALREC09" + bytes(100))
        keyless = self.source.parent / "keyless state"
        cases = [((record,), keyless, 1, b"a private recording key directory owned by this user is required"),
                 ((record, corrupt), state, 2, b"recording authentication failed"),
                 ((unknown, record), state, 1, b"invalid or unsupported recording"),
                 ((record, self.source.with_name("absent.salrec")), state, 2, b"cannot read a valid recording")]
        for records, owner, index, why in cases:
            for prune in (False, True):
                run = self.sources_run(kept, *records, prune=prune, state=owner)
                self.assertEqual((run.returncode, run.stdout, run.stderr),
                                 (2, b"", b"salus: cannot determine the sources --keep recording %d needs: %s; nothing was "
                                          b"removed\n" % (index, why)), (records, prune))
                self.assertEqual(self.store_entries(kept), before)
        self.assertFalse(keyless.exists())
        # 저장소 경로가 심볼릭 링크이면 표기와 상관없이 거부한다.
        link = self.source.parent / "store link"
        os.symlink(kept, link)
        for spelled in (link, str(link) + "/", str(link) + "//"):
            run = self.sources_run(spelled, record, prune=True, state=state)
            self.assertEqual((run.returncode, run.stdout, run.stderr),
                             (2, b"", b"salus: sources requires a directory that is not a symbolic link\n"), spelled)
        self.assertEqual(self.store_entries(kept), before)
        # 지우지 못하면 그때까지 지운 것(없다)과 멈춘 항목을 보고하고 2다. 그 뒤의 정리는 후보만 지우고 낯선 항목은 그대로다.
        if os.geteuid() != 0:
            kept.chmod(0o500)
            try:
                run = self.sources_run(kept, record, prune=True, state=state)
            finally:
                kept.chmod(0o700)
            self.assertEqual((run.returncode, json.loads(run.stdout), run.stderr),
                             (2, dict(expected, removed=[], failed=spare),
                              b'salus: cannot remove a source from the store; "removed" lists the sources removed before '
                              b'it\n'))
            self.assertEqual(self.store_entries(kept), before)
        self.assertEqual(self.sources_report(kept, record, prune=True, state=state), dict(expected, removed=[spare]))
        del before[os.fsencode(spare)]
        self.assertEqual(self.store_entries(kept), before)
        self.assertEqual(self.sources_report(kept, record, prune=True, state=state),
                         dict(expected, stored=1, unneeded=[], removed=[]))
        # 교체 지점의 해시를 담지 않은 이전 판의 단일 소스 여러 판 기록은 판 2 이후를 정할 수 없으므로 거부한다.
        seal, _ = self.aead()
        old = self.source.with_name("old.salrec")
        old_tail = struct.pack("<I", 1) + struct.pack("<QIII", 1, 1, 10, 9) + struct.pack("<I", 0)
        seal(old, b"SALREC01", record_payload(self.source.absolute(), [solo], flags=4 | 16,
                                              outcome=self.NO_OUTCOME, tail=old_tail))
        run = self.sources_run(kept, record, old, prune=True, state=state)
        self.assertEqual((run.returncode, run.stdout, run.stderr),
                         (2, b"", b"salus: cannot determine the sources --keep recording 2 needs: it does not record "
                                  b"the hashes of its reloaded revisions; nothing was removed\n"))
        self.assertEqual(self.store_entries(kept), before)

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_sources_protects_kept_recording_and_key_by_inode(self):
        state = self.key_state()
        kept = state / "salus"
        self.write(self.SOLO)
        record = self.source.with_suffix(".salrec")
        edited = self.SOLO.replace("n + 1", "n * 10")
        code, out, err = self.solo_session(record, kept, state, [("b 10", None), ("c", None), ("c", None),
                                                                 ("reload", edited), ("d 10\nc", None)])
        self.assertEqual((code, out), (0, b"31\n"), err)
        self.source.unlink()
        sealed = record.read_bytes()
        stored_record = kept / sha_hex(sealed).decode()
        record.rename(stored_record)
        os.link(stored_record, record)
        key = kept / "record.key"
        stored_key = kept / sha_hex(key.read_bytes()).decode()
        os.link(key, stored_key)
        spare = kept / sha_hex(b"spare").decode()
        spare.write_bytes(b"spare")
        reasons = {stored_record.name: "kept-recording", key.name: "recording-key", stored_key.name: "recording-key"}
        ignored = [{"name": name, "reason": reasons[name]} for name in sorted(reasons)]
        expected = {"recordings": [{"needed": 2, "missing": []}], "stored": 3, "unneeded": [spare.name], "ignored": ignored}
        before = self.store_entries(kept)
        self.assertEqual(self.sources_report(kept, stored_record, state=state), expected)
        # 저장소 밖의 하드 링크로 기록을 지정해도 저장소 안에 있는 같은 inode를 보호한다.
        self.assertEqual(self.sources_report(kept, record, state=state), expected)
        self.assertEqual(self.store_entries(kept), before)
        self.assertEqual(self.sources_report(kept, stored_record, prune=True, state=state),
                         dict(expected, removed=[spare.name]))
        del before[os.fsencode(spare.name)]
        self.assertEqual(self.store_entries(kept), before)
        replay = self.replays(stored_record, kept, state=state)
        self.assertEqual((replay.returncode, replay.stdout, replay.stderr), (0, b"31\n", b""))

    @unittest.skipUnless(os.name == "posix", "recording is supported on macOS and Linux")
    def test_sources_missing_matches_replay_for_links_fifo_and_wrong_content(self):
        state = self.key_state()
        kept = self.source.parent / "kept"
        self.write(self.SOLO)
        original = self.source.read_bytes()
        record = self.source.with_suffix(".salrec")
        edited = self.SOLO.replace("n + 1", "n * 10")
        code, out, err = self.solo_session(record, kept, state, [("b 10", None), ("c", None), ("c", None),
                                                                 ("reload", edited), ("d 10\nc", None)])
        self.assertEqual((code, out), (0, b"31\n"), err)
        self.source.unlink()
        good = self.source.with_name("good")
        good.write_bytes(original)
        bad = self.source.with_name("bad")
        bad.write_bytes(b"wrong")
        entry = kept / sha_hex(original).decode()
        entry.unlink()
        for case, reason, status in (("good link", "link", 0), ("bad link", "link", 2),
                                     ("FIFO", "special", 2), ("wrong bytes", "content", 2)):
            with self.subTest(case=case):
                if case.endswith("link"):
                    entry.symlink_to("../" + (good if status == 0 else bad).name)
                elif case == "FIFO":
                    os.mkfifo(entry)
                else:
                    entry.write_bytes(bad.read_bytes())
                try:
                    replay = self.replays(record, kept, state=state)
                    self.assertEqual(replay.returncode, status, replay.stderr)
                    if status == 0: self.assertEqual(replay.stdout, b"31\n")
                    report = self.sources_report(kept, record, state=state)
                    self.assertEqual(report["recordings"], [{"needed": 2, "missing": [entry.name] if status else []}])
                    self.assertEqual(report["ignored"], [{"name": entry.name, "reason": reason}])
                    self.assertEqual(report["unneeded"], [])
                finally:
                    entry.unlink()

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "dynamic linker interposition")
    def test_sources_prune_holds_its_lock_through_removal_and_releases_it_on_crash(self):
        import select
        state = self.key_state()
        self.write(self.SOLO)
        baseline = self.source.with_suffix(".salrec")
        self.assertEqual(self.recorded("run", "--record", baseline, self.source, state=state).returncode, 0)
        kept = self.source.parent / "kept"
        kept.mkdir()
        candidate = kept / sha_hex(b"spare").decode()
        candidate.write_bytes(b"spare")
        env = dict(self.prune_interposer(state, candidate.name), SALUS_TEST_PRUNE_PAUSE="1")
        args = [str(BINARY), "sources", str(kept), "--keep", str(baseline), "--prune"]
        with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env) as child:
            try:
                self.assertTrue(select.select([child.stderr], [], [], 10)[0], "prune did not reach isolation")
                self.assertEqual(child.stderr.readline(), b"prune ready\n")
                busy = (2, b"", b"salus: source store is busy; retry after recording or pruning finishes\n")
                prune = self.sources_run(kept, baseline, prune=True, state=state)
                self.assertEqual((prune.returncode, prune.stdout, prune.stderr), busy)
                target = self.source.with_name("blocked.salrec")
                writer = self.recorded("debug", "--record", target, "--keep-sources", kept, self.source, stdin=b"c\n", state=state)
                self.assertEqual((writer.returncode, writer.stdout, writer.stderr), busy)
                self.assertFalse(target.exists())
                self.assertEqual(self.sources_report(kept, baseline, state=state)["unneeded"], [candidate.name])
                self.assertEqual(self.store_entries(kept), {os.fsencode(candidate.name): ("file", b"spare")})
            finally:
                child.kill()
                child.communicate(timeout=10)
        self.assertEqual(self.sources_report(kept, baseline, prune=True, state=state)["removed"], [candidate.name])
        self.assertEqual(list(kept.iterdir()), [])

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "dynamic linker interposition")
    def test_sources_prune_restores_a_candidate_replaced_before_isolation(self):
        state = self.key_state()
        self.write(self.SOLO)
        record = self.source.with_suffix(".salrec")
        run = self.recorded("run", "--record", record, self.source, state=state)
        self.assertEqual(run.returncode, 0, run.stderr)
        kept = self.source.parent / "kept"
        kept.mkdir()
        candidate = kept / sha_hex(b"spare").decode()
        # 격리 직전 호출에서 후보를 교체한다.
        env = self.prune_interposer(state, candidate.name)
        for occupied in (False, True):
            with self.subTest(occupied=occupied):
                candidate.write_bytes(b"spare")
                (kept / "replacement").write_bytes(b"replacement bytes")
                if occupied:
                    (kept / "new-original").write_bytes(b"new original")
                    env["SALUS_TEST_PRUNE_OCCUPIED"] = "1"
                run = subprocess.run([str(BINARY), "sources", str(kept), "--keep", str(record), "--prune"],
                                     capture_output=True, env=env, timeout=12)
                self.assertEqual(run.returncode, 2, (run.stdout, run.stderr))
                report = json.loads(run.stdout)
                self.assertEqual((report["unneeded"], report["removed"], report["failed"]),
                                 ([candidate.name], [], candidate.name))
                if occupied:
                    isolated = report["isolated"]
                    self.assertRegex(isolated, r"^\.salus-prune-[0-9a-f]{32}$")
                    self.assertEqual(candidate.read_bytes(), b"new original")
                    self.assertEqual((kept / isolated).read_bytes(), b"replacement bytes")
                    again = self.sources_report(kept, record, prune=True, state=state)
                    self.assertIn({"name": isolated, "reason": "name"}, again["ignored"])
                    self.assertEqual((kept / isolated).read_bytes(), b"replacement bytes")
                else:
                    self.assertNotIn("isolated", report)
                    self.assertEqual(candidate.read_bytes(), b"replacement bytes")
                    self.assertEqual(list(kept.iterdir()), [candidate])

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "dynamic linker interposition")
    def test_sources_prune_preserves_occupied_isolation_names(self):
        state = self.key_state()
        self.write(self.SOLO)
        record = self.source.with_suffix(".salrec")
        run = self.recorded("run", "--record", record, self.source, state=state)
        self.assertEqual(run.returncode, 0, run.stderr)
        collision = self.source.with_name("collision")
        candidate_name = sha_hex(b"spare").decode()
        probe_env = self.prune_interposer(state, candidate_name)
        for mode in ("always", "once", "unsupported"):
            with self.subTest(mode=mode):
                kept = self.source.with_name(mode)
                kept.mkdir()
                candidate = kept / candidate_name
                candidate.write_bytes(b"spare")
                collision.write_bytes(b"other bytes")
                env = dict(probe_env)
                if mode == "unsupported":
                    env["SALUS_TEST_PRUNE_UNSUPPORTED"] = "1"
                else:
                    env["SALUS_TEST_PRUNE_COLLISION"] = mode
                run = subprocess.run([str(BINARY), "sources", str(kept), "--keep", str(record), "--prune"],
                                     capture_output=True, env=env, timeout=12)
                self.assertTrue(run.stdout, run.stderr)
                report = json.loads(run.stdout)
                self.assertEqual(report["unneeded"], [candidate.name])
                self.assertNotIn("isolated", report)
                occupied = list(kept.glob(".salus-prune-*"))
                if mode == "always":
                    self.assertGreater(len(occupied), 1, (run.stdout, run.stderr))
                else:
                    self.assertEqual(len(occupied), int(mode == "once"), (run.stdout, run.stderr))
                for name in occupied:
                    self.assertEqual(name.read_bytes(), b"other bytes")
                if mode == "once":
                    self.assertEqual((run.returncode, report["removed"], run.stderr), (0, [candidate.name], b""))
                    self.assertNotIn("failed", report)
                    self.assertFalse(candidate.exists())
                else:
                    self.assertEqual((run.returncode, report["removed"], report.get("failed")), (2, [], candidate.name))
                    self.assertEqual(candidate.read_bytes(), b"spare")
                    self.assertEqual(b"exclusive rename is not supported" in run.stderr, mode == "unsupported")


class LiveIoTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name)
        self.source = self.root / "main.sal"

    def commands(self, source):
        self.source.write_text(source, encoding="utf-8")
        yield [str(BINARY), "run", "--engine", "ast", str(self.source)]
        yield [str(BINARY), "run", "--engine", "mir", str(self.source)]
        executable = self.root / "native"
        build = invoke("build", "-o", executable, self.source)
        self.assertEqual(build.returncode, 0, build.stderr)
        yield [str(executable)]

    def test_live_io_loopback_short_read_deadline_capacity_and_eof(self):
        import socket

        source = """module test;
fn send_back(stream: &mut TcpStream, data: &mut Bytes) {
    let count = tcp::write(stream, data, 1000);
    io::println(count);
}
fn main() {
    let listener = tcp::listen_loopback_plaintext(0);
    io::println(tcp::port(listener));
    let stream = tcp::accept(listener, 3000);
    tcp::close_listener(listener);
    let bytes = bytes::new(4);
    io::println(tcp::read(stream, bytes, 5, 1000));
    io::println(tcp::read(stream, bytes, 1, 20));
    var read: i32 = 0;
    while read < 4 {
        let count = tcp::read(stream, bytes, 1, 1000);
        assert(count == 1);
        read += count;
    }
    send_back(stream, bytes);
    io::println(bytes::get(bytes, 0));
    io::println(bytes::get(bytes, 1));
    io::println(bytes::get(bytes, 2));
    io::println(bytes::get(bytes, 3));
    bytes::clear(bytes);
    io::println(tcp::read(stream, bytes, 1, 1000));
}
"""
        for command in self.commands(source):
            with self.subTest(command=command), subprocess.Popen(
                command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True
            ) as process:
                try:
                    ready = process.stdout.readline()
                    self.assertTrue(ready.strip().isdigit(), ready)
                    with socket.create_connection(("127.0.0.1", int(ready)), timeout=3) as peer:
                        self.assertEqual(process.stdout.readline(), "-3\n")
                        self.assertEqual(process.stdout.readline(), "-2\n")
                        payload = b"\x00\x7f\x80\xff"
                        peer.sendall(payload)
                        peer.shutdown(socket.SHUT_WR)
                        with peer.makefile("rb") as received:
                            self.assertEqual(received.read(), payload)
                    stdout, stderr = process.communicate(timeout=3)
                    self.assertEqual((process.returncode, stdout, stderr), (0, "4\n0\n127\n128\n255\n0\n", ""))
                finally:
                    if process.poll() is None:
                        process.kill()

    def test_try_connect_keeps_running_and_releases_failed_descriptors(self):
        import resource
        import socket

        source = """module test;
fn main() {
    for _ in 0..48 {
        let stream = tcp::try_connect_loopback_plaintext(CLOSED_PORT, 30);
        let status = tcp::connect_status(stream);
        assert(status == -1);
    }
    io::println("continued");
    let stream = tcp::try_connect_loopback_plaintext(OPEN_PORT, 1000);
    io::println(tcp::connect_status(stream));
    let data = bytes::from_text("connected", 9);
    io::println(tcp::write(stream, data, 1000));
    tcp::close_stream(stream);
}
"""

        # 실패한 소켓이 새면 뒤의 성공 경로에서 새 디스크립터를 열 수 없다.
        def limit_descriptors():
            _, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
            resource.setrlimit(resource.RLIMIT_NOFILE, (32, hard))

        # 아무도 바인드하지 않은 루프백 포트는 연결을 거부한다. 바인드만 하고 리슨하지 않는 포트는 Linux에서는
        # 거부되지만 macOS에서는 시간 초과(-2)가 되므로, 포트 번호만 얻고 소켓을 닫아 거부를 만든다.
        # 시간 초과는 루프백에서 환경과 무관하게 재현할 수 없어 단언하지 않는다.
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            closed_port = probe.getsockname()[1]
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            listener.listen()
            listener.settimeout(3)
            source = source.replace("CLOSED_PORT", str(closed_port))
            source = source.replace("OPEN_PORT", str(listener.getsockname()[1]))
            for command in self.commands(source):
                with self.subTest(command=command):
                    result = subprocess.run(command, text=True, capture_output=True,
                                            preexec_fn=limit_descriptors, timeout=8)
                    self.assertEqual((result.returncode, result.stdout, result.stderr),
                                     (0, "continued\n0\n9\n", ""))
                    peer, _ = listener.accept()
                    with peer, peer.makefile("rb") as received:
                        peer.settimeout(3)
                        self.assertEqual(received.read(), b"connected")

    def test_try_connect_obeys_live_io_effect_restrictions(self):
        samples = (
            ("fn f() pre(tcp::try_connect_loopback_plaintext(1, 1) == 0) {} fn main() {}",
             "binary I/O is unavailable in a contract, assert predicate or REPL"),
            ("fn main() { assert(tcp::try_connect_loopback_plaintext(1, 1) == 0); }",
             "binary I/O is unavailable in a contract, assert predicate or REPL"),
            ("fn connect() -> i32 { let stream = tcp::try_connect_loopback_plaintext(1, 1); "
             "tcp::connect_status(stream) } async fn main() { task::scope(async |s| { "
             "s.spawn_parallel(connect(), task::Priority::Normal); }).await; }",
             "binary I/O"),
        )
        for source, diagnostic in samples:
            with self.subTest(source=source):
                self.source.write_text("module test; " + source, encoding="utf-8")
                result = invoke("check", self.source)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("[E_TYPE]", result.stderr)
                self.assertIn(diagnostic, result.stderr)

    def test_live_io_lexical_release_and_bounded_file_publication(self):
        source = """module test;
fn fill(output: &mut Bytes) {
    bytes::push(output, 0);
    bytes::push(output, 128);
    bytes::push(output, 255);
}
fn main() {
    for i in 0..12 {
        let temporary = bytes::new(1048576);
        fill(temporary);
    }
    let bytes = bytes::new(3);
    fill(bytes);
    io::println(file::publish_new("image.dcm", bytes));
    io::println(file::publish_new("image.dcm", bytes));
    io::println(file::publish_new("missing/image.dcm", bytes));
    let text = bytes::from_text("synthetic", 9);
    io::println(bytes::to_text(text));
    io::println(file::publish_new("image.dcm", text));
    let small = bytes::new(2);
    io::println(file::read("image.dcm", small));
    io::println(bytes::len(small));
    let loaded = bytes::new(3);
    io::println(file::read("image.dcm", loaded));
    io::println(bytes::get(loaded, 2));
}
"""
        for index, command in enumerate(self.commands(source)):
            directory = self.root / str(index)
            directory.mkdir()
            result = subprocess.run(command, cwd=directory, capture_output=True, text=True, timeout=10)
            self.assertEqual((result.returncode, result.stdout, result.stderr),
                             (0, "0\n1\n-1\nsynthetic\n-4\n-3\n0\n3\n255\n", ""))
            self.assertEqual([p.name for p in directory.iterdir()], ["image.dcm"])
            self.assertEqual((directory / "image.dcm").read_bytes(), b"\x00\x80\xff")

    def test_live_io_borrow_cannot_move_alias_or_escape(self):
        samples = (
            ("fn f(input: &Bytes) {} fn main() {}", "E_SYNTAX"),
            ("fn f(input: &mut Bytes) { let alias = input; } fn main() {}", "E_MOVE"),
            ("fn f(input: &mut Bytes) -> Bytes { input } fn main() {}", "E_MOVE"),
            ("fn f(input: &mut Bytes) { bytes::drop(input); } fn main() {}", "E_MOVE"),
            ("fn f(a: &mut Bytes, b: &mut Bytes) {} "
             "fn main() { let x = bytes::new(1); f(x, x); }", "E_MOVE"),
            ("fn main() { let x = bytes::new(1); bytes::push(x, bytes::get(x, 0)); }", "E_MOVE"),
            ("fn main() { let x = bytes::new(1); let y = x; bytes::drop(x); }", "E_MOVE"),
            ("fn main() { let x = bytes::new(1); bytes::drop(x); bytes::clear(x); }", "E_MOVE"),
            ("fn count(x: &mut Bytes) -> i32 { bytes::len(x) } "
             "fn main() { let x = bytes::new(1); assert(count(x) == 0); }", "E_TYPE"),
            ("async fn f(x: &mut Bytes) {} fn main() {}", "E_TYPE"),
            ("fn allocate() -> i32 { let data = bytes::new(1); bytes::len(data) } "
             "async fn main() { task::scope(async |s| { "
             "s.spawn_parallel(allocate(), task::Priority::Normal); }).await; }", "E_TYPE"),
        )
        for body, diagnostic in samples:
            with self.subTest(body=body):
                self.source.write_text("module test; " + body, encoding="utf-8")
                result = invoke("check", self.source)
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn(f"[{diagnostic}]", result.stderr)

    def test_live_io_recording_is_refused_before_execution(self):
        source = program('io::println("started"); let bytes = bytes::new(1);')
        record = self.root / "run.salrec"
        fixture = self.root / "unopened-fifo"
        os.mkfifo(fixture)
        key_state = self.root / "new-state"
        env = dict(os.environ, XDG_STATE_HOME=str(key_state))
        for command in self.commands(source):
            flags = ["--record", str(record), "--input", str(fixture)]
            if command[0] == str(BINARY):
                command[-1:-1] = flags
            else:
                command += flags
            result = subprocess.run(command, capture_output=True, text=True, timeout=10, env=env)
            self.assertEqual((result.returncode, result.stdout), (2, ""), result.stderr)
            self.assertIn("binary I/O is unavailable in recording or replay", result.stderr)
            self.assertFalse(record.exists())
            self.assertFalse(key_state.exists())

        debug = invoke("debug", self.source)
        self.assertEqual((debug.returncode, debug.stdout), (1, ""))
        self.assertIn("binary I/O is unavailable in debugging", debug.stderr)

        self.source.write_text('module job; async fn main() { let data = bytes::new(1); }', encoding="utf-8")
        executable = self.root / "task-native"
        build = invoke("build", "-o", executable, self.source)
        self.assertEqual(build.returncode, 0, build.stderr)
        result = subprocess.run([executable, "--schedule-path", "1"], capture_output=True, text=True, timeout=10)
        self.assertEqual((result.returncode, result.stdout), (2, ""), result.stderr)
        self.assertIn("binary I/O is unavailable in recording or replay", result.stderr)


if __name__ == "__main__":
    run_cli_unittest(globals())
