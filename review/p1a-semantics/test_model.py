"""§8.5 축소 입력의 기대 진단과 평가 관측을 고정한다."""

from pathlib import Path
import random
import sys
import unittest

from cases import CASES, CELL_CASES, WAVE_CASES
from cell_model import Result, evaluate
from cell_source import source as cell_source
from compare import diagnostic_found
from model import analyze


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools/doccheck'))
from design_syntax import DesignGrammar, Source


class Ownership(unittest.TestCase):
    def test_moved_owner_drops_once(self):
        term = CASES["move"]
        self.assertEqual(analyze(term), (None, ("use:second", "drop:first")))

    def test_move_then_use_is_static_error(self):
        term = CASES["use-after-move"]
        self.assertEqual(analyze(term), ("E_MOVE", ()))

    def test_lexical_shared_and_exclusive_loans(self):
        prefix = (("own", "a"), ("borrow", "shared", "a", "shared"))
        self.assertEqual(analyze(prefix + (("borrow", "other", "a", "shared"), ("use", "other"))),
                         (None, ("use:other", "drop:a")))
        self.assertEqual(analyze(prefix + (("borrow", "exclusive", "a", "exclusive"),)),
                         ("E_BORROW", ()))
        self.assertEqual(analyze(prefix + (("move", "second", "a"),)), ("E_BORROW", ()))

    def test_local_loan_does_not_escape_scope(self):
        term = (("own", "a"), ("block", (("own", "b"), ("retain", "a", "b"))))
        self.assertEqual(analyze(term, phase=2), ("E_LIFETIME", ()))

    def test_nested_panic_notifies_before_reverse_destruction(self):
        term = CASES["panic-scope"]
        self.assertEqual(analyze(term), (None, ("panic:notify", "drop:last", "drop:first", "drop:outer")))

    def test_nested_normal_destruction_keeps_caller_live(self):
        self.assertEqual(analyze(CASES["normal-scope"]),
                         (None, ("drop:last", "drop:first", "use:outer", "drop:outer")))

    def test_argument_effects_are_left_to_right_before_call_result(self):
        self.assertEqual(analyze(CASES["argument-order"]),
                         (None, ("arg:left", "arg:right", "sum:10")))

    def test_seeded_normal_scopes_match_explicit_lifetime_order(self):
        rng = random.Random(8501)
        for index in range(32):
            names = tuple(f"guard_{i}" for i in range(rng.randint(1, 3)))
            moved = rng.choice(names)
            left, right = rng.randint(0, 7), rng.randint(0, 7)
            body = tuple(("own", name) for name in names) + (
                ("move", "last", moved), ("add", (("left", left), ("right", right))))
            term = (("own", "outer"), ("block", body), ("use", "outer"))
            others = tuple(f"drop:{name}" for name in reversed(names) if name != moved)
            expected = ("arg:left", "arg:right", f"sum:{left + right}", f"drop:{moved}",
                        *others, "use:outer", "drop:outer")
            with self.subTest(index=index):
                self.assertEqual(analyze(term), (None, expected))

    def test_a_panic_does_not_hide_a_later_static_error(self):
        term = (("own", "a"), ("move", "b", "a"), ("panic",), ("use", "a"))
        self.assertEqual(analyze(term), ("E_MOVE", ()))


class TasksAndCallbacks(unittest.TestCase):
    def test_mvp_owns_future_and_awaits_borrowed_request_in_place(self):
        term = (("own", "client"), ("task", "local", (("move", "client"),),
                (("await_now", (("shared", "client"),)),), "join"))
        self.assertEqual(analyze(term), (None, ("task:local", "await", "task:join", "drop:client")))

    def test_borrowed_future_stored_only_in_phase_two(self):
        term = (("own", "client"), ("future", "request", (("shared", "client"),)),
                ("await", "request"))
        self.assertEqual(analyze(term), ("E_BORROW", ()))
        self.assertEqual(analyze(term, phase=2), (None, ("await", "drop:client")))

    def test_gateway_local_borrow_and_drop_release_child_before_owner(self):
        term = (("own", "ctx"), ("task", "local", (("shared", "ctx"),), (("own", "request"),), "drop"),
                ("move", "returned", "ctx"))
        self.assertEqual(analyze(term), ("E_BORROW", ()))
        self.assertEqual(analyze(term, phase=2),
                         (None, ("task:local", "task:drop", "drop:request", "drop:ctx")))

    def test_parallel_borrow_rejects_both_parent_drop_and_leak(self):
        for end in ("drop", "leak"):
            with self.subTest(end=end):
                term = (("own", "ctx"), ("task", "parallel", (("shared", "ctx"),), (), end))
                self.assertEqual(analyze(term, phase=2), ("E_BORROW", ()))

    def test_rc_leak_neither_polls_nor_drops_inaccessible_child(self):
        term = (("own", "root"), ("task", "local", (), (("own", "child"),), "leak"),
                ("use", "root"))
        self.assertEqual(analyze(term, phase=2),
                         (None, ("task:local", "task:leak", "use:root", "drop:root")))
        self.assertEqual(analyze((("rc_leak", "ordinary"),)), (None, ("rc:leak",)))
        for value in ("secret", "hardware"):
            with self.subTest(value=value):
                self.assertEqual(analyze((("rc_leak", value),)), ("E_LIFETIME", ()))
                capture = (("own", "a", value), ("task", "local", (("move", "a"),), (), "leak"))
                self.assertEqual(analyze(capture), ("E_LIFETIME", ()))

    def test_viewer_reduction_and_original_borrowed_callback(self):
        prefix = (("own", "app"), ("own", "cursor", "ui_cell"))
        reduced = prefix + (("block", (("borrow", "view", "cursor", "shared"),
                                        ("cell_write", "view"))),)
        self.assertEqual(analyze(reduced), (None, ("cell:write", "drop:cursor", "drop:app")))
        stored = prefix + (("retain", "cursor", "app"),)
        self.assertEqual(analyze(stored), ("E_BORROW", ()))
        self.assertEqual(analyze(stored, phase=2), (None, ("drop:cursor", "drop:app")))
        with self.assertRaisesRegex(ValueError, "retained loan"):
            analyze(stored + (("move", "new_cursor", "cursor"),), phase=2)
        reversed_order = (("own", "cursor", "ui_cell"), ("own", "app"), ("retain", "cursor", "app"))
        self.assertEqual(analyze(reversed_order, phase=2), ("E_LIFETIME", ()))


class ViewerSyntax(unittest.TestCase):
    def test_render_free_callback_is_a_complete_design_module(self):
        grammar = DesignGrammar((ROOT / "spec/grammar.ebnf").read_text(encoding="utf-8"))
        fixture = Path(__file__).with_name("viewer_callback.sal").read_text(encoding="utf-8")
        Source(grammar, fixture).parse("file")
        self.assertNotIn("doc:", fixture)
        self.assertNotIn("med.render", fixture)


class TypedCells(unittest.TestCase):
    def test_independent_value_and_error_expectations(self):
        # 값과 판정은 소스 생성기 및 CLI와 독립적으로 여기서 정한다.
        expected = {
            "cell-owner-move": Result(None, "5\n"),
            "cell-shared-same-location": Result(None, "8\n8\n12\n"),
            "cell-viewer-callback": Result(None, "20\n20\n"),
            "cell-closure-instances": Result(None, "27\n87\n"),
            "cell-closure-snapshot": Result(None, "2\n7\n"),
            "cell-pure-guard": Result(None, "5\n"),
            "cell-move-during-loan": Result("loan-owner-move"),
            "cell-move-during-call": Result("loan-owner-move"),
            "cell-use-after-capture": Result("owner-already-moved"),
            "cell-capture-borrowed-alias": Result("borrowed-capture"),
            "cell-move-out-of-capture": Result("captured-owner-move"),
            "cell-capture-needs-explicit-borrow": Result("explicit-borrow"),
            "cell-closure-argument-type": Result("argument-type"),
            "cell-closure-value-escape": Result("closure-value"),
            "cell-guard-panics": Result(None, "4\n", panicked=True),
            "cell-guard-write": Result("guard-cell-write"),
            "cell-guard-output": Result("guard-output"),
            "cell-guard-indirect-write": Result("guard-cell-write"),
        }
        self.assertEqual(set(CELL_CASES), set(expected))
        self.assertTrue(set(CASES).isdisjoint(CELL_CASES))
        for name, term in CELL_CASES.items():
            with self.subTest(name=name):
                self.assertEqual(evaluate(term), expected[name])

    def test_generated_cell_terms_are_complete_design_modules(self):
        grammar = DesignGrammar((ROOT / "spec/grammar.ebnf").read_text(encoding="utf-8"))
        for name, term in CELL_CASES.items():
            with self.subTest(name=name):
                Source(grammar, cell_source(term)).parse("file")

    def test_diagnostic_matching_requires_reason_and_one_record(self):
        expected = ("E_MOVE", "while a shared Cell reference is live")
        good = "fixture.sal:5:15: [E_MOVE] cannot move while a shared Cell reference is live\n"
        self.assertTrue(diagnostic_found(good, expected))
        self.assertFalse(diagnostic_found("fixture.sal:5:15: [E_MOVE] use of moved value\n", expected))
        self.assertFalse(diagnostic_found(good + good, expected))
        self.assertFalse(diagnostic_found(good.replace("E_MOVE", "E_TYPE"), expected))


class Purity(unittest.TestCase):
    def test_phi_map_retains_protection_for_pure_calls(self):
        term = (("phi_map", (("call", "predicate"),)),)
        self.assertEqual(analyze(term, functions={"predicate": (("compute",),)}), (None, ("phi",)))

    def test_phi_map_rejects_outer_cell_write_and_dynamic_sink(self):
        effectful = {"safe": (("compute",),), "log": (("sink",),), "indirect": (("call", "log"),)}
        for expression in ((("cell_write",),), (("dispatch", ("safe", "indirect")),),
                           (("dispatch", ("missing",)),)):
            with self.subTest(expression=expression):
                self.assertEqual(analyze((("phi_map", expression),), functions=effectful), ("E_PHI", ()))


class Compositions(unittest.TestCase):
    def test_seeded_local_loan_releases_after_await_join_drop_or_panic(self):
        rng = random.Random(8502)
        for finish in ("join", "drop", "panic"):
            for mode in ("shared", "exclusive"):
                for sample in range(8):
                    guards = tuple(f"guard_{index}" for index in range(rng.randint(1, 3)))
                    await_owner = rng.choice(guards)
                    body = tuple(("own", name) for name in guards) + (
                        ("await_now", ((rng.choice(("shared", "exclusive")), await_owner),)),)
                    if finish == "panic":
                        body += (("panic",), ("use", await_owner))
                    end = "join" if finish == "panic" else finish
                    term = (("own", "ctx"), ("task", "local", ((mode, "ctx"),), body, end),
                            ("move", "returned", "ctx"), ("use", "returned"))
                    boundary = "panic:notify" if finish == "panic" else f"task:{end}"
                    expected = ("task:local", "await", boundary,
                                *(f"drop:{name}" for name in reversed(guards)),
                                "use:returned", "drop:ctx")
                    with self.subTest(finish=finish, mode=mode, sample=sample):
                        self.assertEqual(analyze(term), ("E_BORROW", ()))
                        self.assertEqual(analyze(term, phase=2), (None, expected))

    def test_seeded_phi_dispatch_requires_all_call_chains_to_be_pure(self):
        rng = random.Random(8503)
        for effect in (None, "cell_write", "sink", "unresolved"):
            for sample in range(8):
                functions = {"pure": (("compute",),)}
                if effect != "unresolved":
                    functions["leaf"] = (("compute",) if effect is None else (effect,),)
                target = "leaf"
                for index in range(rng.randint(1, 3)):
                    name = f"call_{index}"
                    functions[name] = (("call", target),)
                    target = name
                choices = ["pure", target]
                rng.shuffle(choices)
                term = (("phi_map", (("dispatch", tuple(choices)),)),)
                with self.subTest(effect=effect, sample=sample):
                    self.assertEqual(analyze(term, functions=functions),
                                     (None, ("phi",)) if effect is None else ("E_PHI", ()))


class WaveSemantics(unittest.TestCase):
    def test_wave_case_names_are_disjoint_from_existing_suites(self):
        self.assertTrue(set(WAVE_CASES).isdisjoint(CASES))
        self.assertTrue(set(WAVE_CASES).isdisjoint(CELL_CASES))
        self.assertEqual(len(WAVE_CASES), 8)

    def test_timeout_cancels_phase_two_borrowed_child_before_parent_mutation(self):
        term = WAVE_CASES["wave-scoped-timeout-borrow-cancel"].term
        self.assertEqual(analyze(term, phase=1), ("E_BORROW", ()))
        self.assertEqual(
            analyze(term, phase=2),
            (None, ("task:local", "drop:child", "task:timeout", "mutate:ctx", "drop:ctx")),
        )
        # Mutating while a shared loan is still active in the same scope is rejected.
        active = (("own", "ctx"), ("borrow", "r", "ctx", "shared"), ("mutate", "ctx"))
        self.assertEqual(analyze(active, phase=2), ("E_BORROW", ()))

    def test_secret_zeroizes_before_drop_on_normal_and_panic_unwind_and_blocks_sinks(self):
        normal = WAVE_CASES["wave-secret-move-and-drop"].term
        self.assertEqual(analyze(normal), (None, ("use:moved_key", "zeroize:key", "drop:key")))
        self.assertEqual(analyze(WAVE_CASES["wave-secret-use-after-move-rejected"].term), ("E_MOVE", ()))
        self.assertEqual(analyze(WAVE_CASES["wave-secret-print-rejected"].term), ("E_PHI", ()))
        unwind = (("own", "key", "secret"), ("panic",), ("use", "key"))
        self.assertEqual(analyze(unwind), (None, ("panic:notify", "zeroize:key", "drop:key")))

    def test_post_reveal_phi_taint_emits_warning_only_in_precise_mode(self):
        term = WAVE_CASES["wave-phi-precise-post-reveal-taint"].term
        self.assertEqual(analyze(term, precise=False), (None, ("reveal.tag", "sink:derived")))
        self.assertEqual(
            analyze(term, precise=True),
            (None, ("reveal.tag", "sink:derived", "warn:W_PHI_PRECISE")),
        )
        untainted = (("own", "plain", "plain_str"), ("derive_str", "copy", "plain"), ("plaintext_sink", "copy"))
        self.assertEqual(analyze(untainted, precise=True), (None, ("sink:copy",)))

    def test_checked_div_recovers_while_plain_div_by_zero_unwinds_in_reverse_order(self):
        term = WAVE_CASES["wave-checked-div-vs-failstop"].term
        self.assertEqual(
            analyze(term),
            (None, ("arg:c_num", "arg:c_den", "checked:none", "arg:f_num", "arg:f_den", "panic:notify", "drop:outer")),
        )
        ok_div = (
            ("own", "outer"),
            ("checked_div", (("a", 12), ("b", 3))),
            ("div", (("c", 10), ("d", 2))),
            ("use", "outer"),
        )
        self.assertEqual(
            analyze(ok_div),
            (None, ("arg:a", "arg:b", "checked:some:4", "arg:c", "arg:d", "quot:5", "use:outer", "drop:outer")),
        )

    def test_seeded_secret_timeout_and_div_ordering(self):
        rng = random.Random(8504)
        for sample in range(32):
            owner_kind = rng.choice(("ordinary", "secret"))
            ending = rng.choice(("timeout", "join"))
            c_den = rng.choice((0, 2, 3))
            d_den = rng.choice((0, 2))
            child_guard = f"cg_{sample}"
            term = (
                ("own", "ctx", owner_kind),
                ("task", "local", (("shared", "ctx"),), (("own", child_guard),), ending),
                ("mutate", "ctx"),
                ("checked_div", (("c_l", 12), ("c_r", c_den))),
                ("div", (("d_l", 8), ("d_r", d_den))),
                ("use", "ctx"),
            )
            task_events = (
                ("task:local", f"drop:{child_guard}", "task:timeout")
                if ending == "timeout"
                else ("task:local", "task:join", f"drop:{child_guard}")
            )
            c_ev = "checked:none" if c_den == 0 else f"checked:some:{12 // c_den}"
            d_tail = ("panic:notify",) if d_den == 0 else (f"quot:{8 // d_den}", "use:ctx")
            drop_tail = ("zeroize:ctx", "drop:ctx") if owner_kind == "secret" else ("drop:ctx",)
            expected = (*task_events, "mutate:ctx", "arg:c_l", "arg:c_r", c_ev,
                        "arg:d_l", "arg:d_r", *d_tail, *drop_tail)
            with self.subTest(sample=sample, owner_kind=owner_kind, ending=ending, c_den=c_den, d_den=d_den):
                self.assertEqual(analyze(term, phase=1), ("E_BORROW", ()))
                self.assertEqual(analyze(term, phase=2), (None, expected))


if __name__ == "__main__":
    unittest.main()
