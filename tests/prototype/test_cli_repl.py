"""Salus prototype CLI regression suite (test_cli_repl)."""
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


class PrototypeCLIRepl(PrototypeCLIBase):

    def test_explicit_generic_methods_preserve_nominal_types_and_ownership(self):
        self.modules({
            "lib/left.sal": "module lib.left; export struct Value { export code: i32; }\n",
            "lib/right.sal": "module lib.right; export struct Value { export name: String; }\n",
            "lib/bridge.sal": "module lib.bridge; export import lib.left.{Value as PublicValue};\n",
            "lib/echo.sal": '''module lib.echo;
fn offset(n: i32) -> i32 { n + 1 }
export struct Echo {
    export n: i32;
    export fn echo<T>(&self, v: T) -> T {
        fn nested(value: T) -> T { value }
        let copied: T = nested(v);
        copied
    }
    export fn checked<T>(&mut self, v: T, maybe: Option<T> = None) -> Result<T>
        pre(self.n >= 0) {
        self.n = offset(self.n);
        Ok(maybe ?? v)
    }
    export fn finish<T>(self, v: T, count: i32) -> T {
        if count == 0 { v } else { self.finish::<T>(v, count - 1) }
    }
}
''',
        })
        source = '''module experiment;
import lib.left;
import lib.right;
import lib.bridge.PublicValue as Item;
import lib.echo.Echo;
fn offset(n: i32) -> i32 { n + 100 }
fn main() -> Result<void> {
    var echo = Echo { n: 0 };
    io::println(echo.echo::<i32>(41));
    io::println(echo.echo::<left::Value>(Item { code: 19 }).code);
    io::println(echo.echo::<Item>(left::Value { code: 20 }).code);
    let owned = echo.echo::<right::Value>(right::Value { name: String::from("owned") });
    io::println(owned.name);
    let text = echo.checked::<String>(String::from("fallback"))?;
    io::println(echo.n);
    let wrapped: Result<String> = Ok(text);
    io::println(echo.finish::<Result<String>>(wrapped, 2)?);
    Ok(())
}
'''
        self.write(source)
        self.assert_engines((0, "41\n19\n20\nowned\n1\nfallback\n", ""))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        declaration = invoke("fmt", self.source.parent / "lib/echo.sal")
        self.assertEqual((declaration.returncode, declaration.stderr), (0, ""))
        self.assertIn("fn echo<T>(", declaration.stdout)
        self.assertIn("echo.finish::<Result<String>>(wrapped, 2)?", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)
        report = json.loads(invoke("inspect", self.source).stdout)
        method = next(item for item in report["occurrences"] if item.get("detail") == "echo::<i32> -> i32")
        self.assertEqual(report["definitionSources"][str(method["definition"]["source"])]["path"], "lib/echo.sal")

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_explicit_generic_method_default_keeps_loaded_specialization_across_reload(self):
        source = '''module experiment;
struct Echo { fn offset<T>(&self, n: i32) -> i32 { n + 3 } }
fn gate() -> i32 { 0 }
fn value(n: i32 = Echo {}.offset::<i32>(gate())) -> i32 { n }
'''
        self.write(source)
        with self.live_native_repl(self.source) as (child, console, _, _):
            self.native_pause(child, ":break gate\nvalue()\n", "experiment::gate", 1)
            self.write(source.replace("n + 3", "n + 4").replace("offset::<i32>", "offset::<String>"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_repl_diagnostic(child, ":clear gate\n", b"Native breakpoint cleared:")
            console(":continue\n", "3")
            console("value()\n", "4")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    def test_async_move_owns_delayed_reusable_handler_results(self):
        source = '''module async_move_test;
struct Token { label: str; ~Token() { trace::audit(self.label); } }
fn token(label: str) -> Token { Token { label } }
fn checked(n: i32) -> Result<u8> { u8::try_from(n) }
async fn main() {
    var seed: i32 = 7;
    let spared = token("not captured");
    let make = move |msg: Token, n: i32| {
        let seed = seed + 1;
        async move {
            let seed = seed + 1;
            io::println(msg.label);
            time::sleep_until(1).await;
            let byte = checked(n)?;
            io::println(seed);
            Ok(byte)
        }
    };
    seed = 80;
    let first = make(token("first"), -1);
    let second = make(token("second"), 3);
    let unused = make(token("unused"), 7);
    let _ = unused;
    trace::audit("created");
    io::println("created");
    let forwarded = (|packet| packet)(second);
    match first.await { Ok(_) => io::println("unexpected"), Err(_) => io::println("failed") };
    match forwarded.await { Ok(n) => io::println(n), Err(_) => io::println("unexpected") };
    io::println(spared.label);
    io::println(seed);
}
'''
        self.write(source)
        self.assert_engines((0, "created\nfirst\nfailed\nsecond\n9\n3\nnot captured\n80\n",
                             "audit:unused\naudit:created\naudit:first\naudit:second\naudit:not captured\n"))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.assertIn("async move {", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)
        parsed = self.inspect(formatted.stdout)
        self.assertTrue(any(item["name"] == "byte" for item in parsed["symbols"]))

    def test_unread_result_and_owned_future_bindings_are_rejected_before_execution(self):
        output = self.source.parent / "unused"
        for binding, name, diagnostic in (
            ("let item = u8::try_from(256);", "item", "unused Result"),
            ("let done: Result<void> = store();", "done", "unused Result"),
            ("let job = async move { io::println(1); };", "job", "unused owned future"),
            ("var _pending = store(); _pending = store();", "_pending", "unused Result"),
            ("let shadow = store(); { let shadow = store(); let _ = shadow; }", "shadow", "unused Result"),
            ("let moved = store(); let unread = moved;", "unread", "unused Result"),
        ):
            with self.subTest(binding=binding):
                line = self.entry("fn store() -> Result<void> { let _ = u8::try_from(256)?; }", binding)
                advice = "await it" if diagnostic.endswith("future") else "handle it"
                expected = (f"{self.source}:{line}:{binding.index(name) + 5}: [E_TYPE] "
                            f"{diagnostic} bound to `{name}`; {advice} or bind it with `let _ =`\n")
                for args in (("check",), ("run", "--engine", "ast"), ("run", "--engine", "mir"),
                             ("build", "-o", output), ("debug",)):
                    result = invoke(*args, self.source, stdin="c\n")
                    self.assertEqual((result.returncode, result.stdout, result.stderr), (1, "", expected), args)
                self.assertFalse(output.exists())
        for value in ("store()", "async move {}"):
            self.assertIn("discard with `let _ =`", self.reject(
                "module proof; fn store() -> Result<void> { Ok() } fn main() { var _ = " + value + "; }", "E_TYPE"))

    def test_unread_bindings_share_the_diagnostic_budget_and_block_tests(self):
        self.write("""module proof;
fn store() -> Result<void> { Ok() }
#[test] fn checked() {
    io::println("test body");
    let stored = store();
    let queued = async move {};
}
fn independent() { unknown; }
fn main() {}
""")
        checked = invoke("check", "--max-errors", "3", self.source)
        self.assertEqual((checked.returncode, checked.stdout), (1, ""))
        diagnostics = checked.stderr.splitlines()
        self.assertEqual(len(diagnostics), 3, checked.stderr)
        self.assertIn(":5:9: [E_TYPE] unused Result bound to `stored`", diagnostics[0])
        self.assertIn(":6:9: [E_TYPE] unused owned future bound to `queued`", diagnostics[1])
        self.assertIn(":8:20: [E_NAME] unknown name `unknown`", diagnostics[2])
        limited = invoke("check", "--max-errors", "2", self.source)
        self.assertEqual(limited.stderr.splitlines(), diagnostics[:2])
        tested = invoke("test", self.source)
        self.assertEqual(tested.returncode, 1, tested)
        self.assertIn(diagnostics[0], tested.stdout + tested.stderr)
        self.assertNotIn("test body", tested.stdout + tested.stderr)

    def test_pattern_declarations_cannot_hide_unread_results_or_owned_futures(self):
        output = self.source.parent / "unused-pattern"
        for binding, diagnostic in (
            ("var _ | _ = store();", "discard with `let _ =`"),
            ("let r | r = store();", "unused Result bound to `r`; handle it or bind it with `let _ =`"),
            ("let r = store() else { return Ok(); };",
             "unused Result bound to `r`; handle it or bind it with `let _ =`"),
            ("let _ | _ = store();", "discard with `let _ =`"),
            ("let r | _ = store();", "discard with `let _ =`"),
            ("let _ = store() else { return Ok(); };", "discard with `let _ =`"),
            ("let _: Result<void> = store();", "discard with `let _ =`"),
            ("var _ | _ = async move { io::println(77); };", "discard with `let _ =`"),
        ):
            with self.subTest(binding=binding):
                self.write("""module proof;
fn store() -> Result<void> { let _ = u8::try_from(300)?; }
fn outer() -> Result<void> {
    """ + binding + """
}
#[test] fn checked() { let _ = outer(); }
fn main() {
    match outer() { Ok(()) => io::println("success"), Err(_) => io::println("failed") }
}
""")
                for args in (("check",), ("run", "--engine", "ast"), ("run", "--engine", "mir"),
                             ("build", "-o", output), ("test",), ("debug",)):
                    result = invoke(*args, self.source, stdin="c\n")
                    summary = "0 passed, 0 failed, 1 errors\n" if args == ("test",) else ""
                    self.assertEqual((result.returncode, result.stdout), (1, summary), args)
                    self.assertEqual(result.stderr, f"{self.source}:4:9: [E_TYPE] {diagnostic}\n", args)
                self.assertFalse(output.exists())

    def test_repl_keeps_top_level_results_and_checks_bindings_in_nested_scopes(self):
        self.write("""module librepl;
struct Failure { code: i32; }
fn store() -> Result<i32, Failure> { Result::Err(Failure { code: 7 }) }
""")
        cells = "let kept = store()\nmatch kept { Result::Ok(n) => n, Result::Err(e) => e.code }\n"
        ast = self.repl(cells, self.source)
        self.assertEqual((ast.returncode, ast.stdout, ast.stderr), (0, "kept : Result<i32, Failure>\n7\n", ""))

        block = self.repl('{ io::println("cell body"); let pending = store(); }\n7\n', self.source)
        self.assertEqual((block.returncode, block.stdout, block.stderr),
                         (0, "7\n", "cell:1:33: [E_TYPE] unused Result bound to `pending`; "
                          "handle it or bind it with `let _ =`\n"))

        native = self.repl("let kept = store()\n7\n", "--engine", "native", self.source)
        self.assertEqual((native.returncode, native.stdout, native.stderr),
                         (0, "7\n", "cell:1:1: [E_TYPE] static check failed\n"))

        with self.source.open("a", encoding="utf-8") as source:
            source.write("fn unread() { let pending = store(); }\n")
        loaded = self.repl("7\n", self.source)
        self.assertEqual((loaded.returncode, loaded.stdout), (1, ""))
        self.assertIn("unused Result bound to `pending`", loaded.stderr)

    def test_explicit_async_call_discard_evaluates_arguments_defaults_and_cleanup(self):
        self.write("""module proof;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
fn make(label: str) -> Guard { io::println(label); Guard { label } }
async fn cold(first: Guard, second: Guard, last: Guard = make("default")) pre(false) {
    io::println("body");
    time::sleep_until(20).await;
}
fn main() {
    let _ = cold(second: make("second"), first: make("first"));
    io::println(time::now());
}
""")
        self.assert_engines((0, "second\nfirst\ndefault\n0\n", "audit:default\naudit:first\naudit:second\n"))
        source = self.source.read_text(encoding="utf-8")
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""), formatted)
        self.assertIn('let _ = cold(second: make("second"), first: make("first"));', formatted.stdout)
        report = self.inspect(source)
        cold = next(i for i, symbol in enumerate(report["symbols"]) if symbol["name"] == "cold")
        self.assertGreaterEqual(sum(hit.get("symbol") == cold for hit in report["occurrences"]), 2)

    def test_struct_update_keeps_named_replacements_and_moves_only_inherited_fields(self):
        source = '''module update_test;
struct Token { label: str; ~Token() { trace::audit(self.label); } }
struct Pair { first: Token; second: Token; serial: i32; }
struct Box { pair: Pair; }
fn token(label: str) -> Token { io::println(label); Token { label } }
fn base() -> Pair {
    io::println("base");
    Pair { first: token("old first"), second: token("old second"), serial: 7 }
}
fn only_copy(old: &Pair) -> Pair {
    Pair { second: token("new copy second"), first: token("new copy first"), ..old }
}
fn main() {
    {
        let holder = Box { pair: base() };
        let fresh = Pair { serial: 0, first: token("new first"), ..holder.pair };
        io::println(holder.pair.first.label);
        io::println(fresh.second.label);
        let rescued = holder.pair.first;
        let rebuilt = Pair { first: token("rebuilt first"), second: token("rebuilt second"), ..holder.pair };
        let copied = only_copy(&rebuilt);
        io::println(copied.serial);
    };
    let next = Pair { first: token("temporary first"), ..base() };
    io::println(next.second.label);
    let full = Pair { serial: 42, second: token("full second"), first: token("full first"), ..base() };
    io::println(full.serial);
}
'''
        self.write(source)
        self.assert_engines((0,
                             "base\nold first\nold second\nnew first\nold first\nold second\n"
                             "rebuilt first\nrebuilt second\nnew copy second\nnew copy first\n7\n"
                             "temporary first\nbase\nold first\nold second\nold second\n"
                             "full second\nfull first\nbase\nold first\nold second\n42\n",
                             "audit:new copy second\naudit:new copy first\naudit:rebuilt second\naudit:rebuilt first\n"
                             "audit:old first\naudit:old second\naudit:new first\n"
                             "audit:old first\naudit:old second\naudit:old first\naudit:full second\naudit:full first\n"
                             "audit:old second\naudit:temporary first\n"))
        parsed = self.inspect(source)
        names = {i for i, s in enumerate(parsed["symbols"]) if s["name"] == "holder"}
        self.assertEqual(len(names), 1)
        self.assertGreaterEqual(sum(o.get("symbol") in names for o in parsed["occurrences"]), 4)
        formatted = invoke("fmt", self.source)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn("..holder.pair", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)

    def test_anonymous_tuples_context_patterns_projection_and_tools(self):
        source = '''module proof;
enum Failure { Missing }
enum Packet { Payload((i32, bool)) }
fn payload(n: i32) -> Result<(i32, (bool, [i32; 2]), (u8,)), Failure> {
    Ok((n, (true, [n, n + 1]), (7,)))
}
fn print_packet(n: i32) -> Result<(), Failure> {
    let pair = payload(n)?;
    io::println(pair.1.1[1]);
    let (first, (enabled, _), (small)) = pair;
    io::println(first);
    if let Packet::Payload((value, true_flag)) = Packet::Payload((11, enabled)) {
        io::println(value);
        io::println(true_flag);
    }
    match (small, false) { (code, flag) if flag => io::println(flag), (code, _) => io::println(code) }
    Ok(())
}
fn main() {
    let _ = print_packet((5));
    let one: (i32) = (3,);
    let (value) = one;
    io::println(value);
}
'''
        self.write(source)
        self.assert_engines((0, "6\n5\n11\ntrue\n7\n3\n", ""))
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        symbols = json.loads(inspected.stdout)["symbols"]
        self.assertTrue(any(item.get("detail") == "enabled: bool" for item in symbols), inspected.stdout)
        formatted = invoke("fmt", self.source)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn("pair.1.1[1]", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)

    def test_anonymous_tuple_structural_identity_across_modules_and_repl_cells(self):
        library = self.modules({"vendor/maker.sal": '''module vendor.maker;
export struct Token { export code: i32; }
export fn pair(value: i32) -> (Token, bool) { (Token { code: value }, true) }
'''}) / "vendor/maker.sal"
        self.write('''module proof;
import vendor.maker as maker;
import vendor.maker.{Token as PublicToken};
fn report(value: (PublicToken, bool)) {
    let (token, flag) = value;
    io::println(token.code);
    io::println(flag);
}
fn main() { report(maker::pair(5)); }
''')
        self.assert_engines((0, "5\ntrue\n", ""))
        self.write("module proof;\nimport vendor.maker as maker;\nfn main() { let pair = maker::pair(5); }\n")
        library.write_text(library.read_text(encoding="utf-8").replace("export struct", "struct"), encoding="utf-8")
        rejected = invoke("check", self.source)
        self.assertEqual(rejected.returncode, 1, rejected.stderr)
        self.assertIn("[E_MODULE_PRIVATE] the result of `maker::pair`", rejected.stderr)

        commands = ("let left = { struct Temp; (Temp {}, true) }\n"
                    "let peer = { struct Temp; (Temp {}, false) }\n"
                    "var selected = left\nselected = peer\nselected.1\n"
                    "let (_, flag) = selected\nflag\n:quit\n")
        repl = invoke("repl", stdin=commands)
        self.assertEqual(repl.returncode, 0, repl.stderr)
        self.assertIn("[E_TYPE]", repl.stderr)
        self.assertTrue(repl.stdout.endswith("true\nflag : bool\ntrue\n"), repl.stdout)

    def test_general_closures_use_annotations_and_call_argument_context_in_every_engine(self):
        self.write("""module proof;
struct Item { duplicate: bool; }
fn observed(n: i32) -> i32 { io::println(n); n }
fn main() {
    fn inc(n: i32) -> i32 { n + 1 }
    let n: i32 = 4;
    let add = |input: i32| inc(input);
    let twice = |input: i32| -> i32 { input + input };
    let constant = || -> i32 { 7 };
    let truth = || true;
    let shadow = || { fn truth() -> i32 { 2 } truth() };
    io::println(add(n));
    io::println(twice(input: n));
    io::println((|item| !item.duplicate)(Item { duplicate: false }));
    io::println((|left, right: i32| { io::println(30); left + right })(observed(10), observed(20)));
    io::println((|| 7)());
    io::println(constant());
    io::println((|| -> i32 { -9 })());
    io::println(shadow());
    assert(truth() || false);
}
""")
        self.assert_engines((0, "5\n8\ntrue\n10\n20\n30\n30\n7\n7\n-9\n2\n", ""))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.assertIn("let truth = || true;", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)

    def test_async_closures_await_typed_and_inferred_calls_without_capturing_in_every_engine(self):
        self.write('''module proof;
struct Item { value: i32; }
async fn lookup(n: i32) -> Result<i32> { Ok(n + 1) }
async fn print(value: i32) { io::println(value); }
async fn main() {
    let input: i32 = 4;
    let s: i32 = 8;
    let None: i32 = 9;
    let plus = async |input: i32| -> Result<i32> Ok(lookup(input).await?);
    let shadow = async || {
        let input: i32 = 7;
        task::scope(async |s| { s.spawn(print(input)); }).await;
    };
    let choose = async |item: i32?| match item { Some(None) => None, None => 0 };
    let observed: i32 = (async |item| item.value)(Item { value: input }).await;
    io::println(observed);
    shadow().await;
    if let Ok(n) = plus(input).await { io::println(n); }
    io::println(choose(Some(11)).await);
}
''')
        self.assert_engines((0, "4\n7\n5\n11\n", ""))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.assertIn("let shadow = async || {", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_general_closures_keep_the_callers_revision_during_reload(self):
        source = '''module proof;
fn gate() { let marker = 0; }
fn score() -> i32 {
    let callback = |value: i32| value + 4;
    gate();
    callback((|value: i32| value + 1)(0))
}
fn main() { io::println(score()); io::println(score()); }
'''
        candidate = source.replace("value + 4", "value + 7").replace("value + 1", "value + 2")
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 2")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(candidate)
            self.assertIn("updated function bodies", prompt("reload"))
            self.assertIn("[breakpoint]", prompt("c"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"5\n9\n"), err)
        if sys.platform in ("darwin", "linux"):
            self.write(source)
            with self.live_native_repl(self.source) as (child, console, _, _):
                self.native_pause(child, ":break gate\nscore()\n", "proof::gate", 2)
                self.write(candidate)
                self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
                self.native_repl_diagnostic(child, ":clear\n", b"Native breakpoint cleared.")
                console(":continue\n", "5")
                console("score()\n", "9")
                out, err = child.communicate(timeout=12)
            self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_local_functions_run_in_the_callers_revision_during_reload(self):
        source = '''module sample;
fn gate() { let marker = 0; }
fn invoke() -> i32 {
    fn score() -> i32 { 5 }
    gate();
    score()
}
fn main() { io::println(invoke()); io::println(invoke()); }
'''
        candidate = source.replace("{ 5 }", "{ 9 }")
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 2")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(candidate)
            self.assertIn("updated function bodies", prompt("reload"))
            self.assertIn("[breakpoint]", prompt("c"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"5\n9\n"), err)
        if sys.platform in ("darwin", "linux"):
            self.write(source)
            with self.live_native_repl(self.source) as (child, console, _, _):
                self.native_pause(child, ":break gate\ninvoke()\n", "sample::gate", 2)
                self.write(candidate)
                self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
                self.native_repl_diagnostic(child, ":clear\n", b"Native breakpoint cleared.")
                console(":continue\n", "5")
                console("invoke()\n", "9")
                out, err = child.communicate(timeout=12)
            self.assertEqual((child.returncode, out, err), (0, b"", b""))

    def test_local_functions_have_distinct_navigation_symbols(self):
        self.write('''module sample;
fn pick() -> i32 { 1 }
fn main() {
    io::println(pick());
    fn pick() -> i32 { 2 }
    io::println(pick());
    { fn pick() -> i32 { 3 } io::println(pick()); }
    io::println(pick());
}
''')
        result = invoke("inspect", self.source)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        symbols = report["symbols"]
        picks = {index: s["selectionRange"]["start"]["line"] for index, s in enumerate(symbols) if s["name"] == "pick"}
        self.assertEqual(sorted(picks.values()), [1, 4, 6])
        calls = [(entry["range"]["start"]["line"], picks[entry["symbol"]]) for entry in report["occurrences"]
                 if entry.get("symbol") in picks and not entry.get("declaration")]
        self.assertEqual(calls, [(3, 1), (5, 4), (6, 6), (7, 4)])

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_local_function_predicates_keep_their_dynamic_callees_pure_on_reload(self):
        source = '''module sample;
fn gate() { let marker = 0; }
fn leaf() -> bool { true }
fn helper() -> bool { gate(); leaf() }
fn invoke() {
    fn inspect() -> bool { helper() }
    assert(inspect());
}
fn main() { invoke(); }
'''
        widened = (source.replace("{ true }", "{ io::println(77); true }")
                   .replace("{ gate(); leaf() }", "{ true }").replace("assert(inspect());", "inspect();"))
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 2")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(widened)
            self.assertIn("type layout changed", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b""), err)
        if sys.platform in ("darwin", "linux"):
            self.write(source)
            with self.live_native_repl(self.source) as (child, _, _, _):
                self.native_pause(child, ":break gate\ninvoke()\n", "sample::gate", 4)
                self.write(widened)
                refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
                self.assertIn(b"effects required by active local predicates", refused)
                out, err = child.communicate(b":continue\n", timeout=12)
            self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_local_functions_and_module_functions_do_not_share_reload_effects(self):
        source = '''module sample;
fn gate() -> i32 { 2 }
fn helper() -> bool { io::println(99); true }
fn check_value() -> bool { fn helper() -> bool { true } helper() }
fn independent() -> i32 { 5 }
'''
        self.write(source)
        with self.live_native_repl(self.source) as (child, console, _, _):
            self.native_pause(child, ":break gate\n{ let saved = gate(); assert(check_value()); saved }\n",
                              "sample::gate", 1)
            self.write(source.replace("{ 5 }", "{ 9 }"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\n", "2")
            console("independent()\n", "9")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_local_function_predicates_keep_implicit_destructors_pure_on_reload(self):
        source = '''module sample;
struct Token { ~Token() {} }
fn gate() { let marker = 0; }
fn invoke() {
    fn inspect() -> bool { let tokens = [Token {}]; true }
    gate();
    assert(inspect());
}
fn main() { invoke(); }
'''
        widened = source.replace("~Token() {}", "~Token() { io::println(90); }").replace("assert(inspect());", "inspect();")
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 3")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(widened)
            self.assertIn("type layout changed", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b""), err)
        if sys.platform in ("darwin", "linux"):
            self.write(source)
            with self.live_native_repl(self.source) as (child, _, _, _):
                self.native_pause(child, ":break gate\ninvoke()\n", "sample::gate", 2)
                self.write(widened)
                refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
                self.assertRegex(refused, rb"effects required by (active local|native) predicates")
                out, err = child.communicate(b":continue\n", timeout=12)
            self.assertEqual((child.returncode, out, err), (0, b"", b""))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_string_borrows_protect_active_callers_when_return_sources_change(self):
        source = '''module proof;
fn choose(label: &str) -> &str { "static" }
fn gate() { let marker = 0; }
fn take(value: String) {}
fn wrapper() -> i32 {
    let owner = String::from("alpha");
    gate();
    let value = choose(&owner);
    take(owner);
    text::byte_len(value)
}
fn main() { io::println(wrapper()); }
'''
        candidate = source.replace('{ "static" }', '{ label }').replace("    take(owner);\n", "")
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 3")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(candidate)
            self.assertIn("type layout changed", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"6\n"), err)

        self.write(source)
        with self.live_debugger() as (child, prompt):
            self.write(candidate)
            self.assertIn("updated function bodies", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"5\n"), err)

        if sys.platform in ("darwin", "linux"):
            self.write(source)
            with self.live_native_repl(self.source) as (child, console, _, _):
                self.native_pause(child, ":break gate\nwrapper()\n", "proof::gate", 2)
                self.write(candidate)
                refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
                self.assertIn(b"borrowed result of a call in active native code", refused)
                console(":continue\n", "6")
                self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
                self.native_repl_diagnostic(child, ":clear\n", b"Native breakpoint cleared.")
                console("wrapper()\n", "5")
                out, err = child.communicate(timeout=12)
            self.assertEqual((child.returncode, out, err), (0, b"", b""))

    def test_general_parameter_default_dependencies_only_reach_omitting_callers(self):
        self.git("init", "-q")
        source = '''module proof;
fn seed() -> i32 { 1 }
fn choose_default(value: i32 = seed()) -> i32 { value }
#[req("REQ_OMITTED")] fn omitted() -> i32 { choose_default() }
#[req("REQ_SUPPLIED")] fn supplied() -> i32 { choose_default(7) }
#[test] fn check_omitted() { let observed = omitted(); }
#[test] fn check_supplied() { let observed = supplied(); }
'''
        self.write(source)
        base = self.revision()
        self.write(source.replace("{ 1 }", "{ 2 }"))
        changed = self.revision()
        report = self.impact(base + ".." + changed)
        self.assertEqual([(c["kind"], c["after"]["name"]) for c in report["changes"]], [("modified", "seed")])
        self.assertEqual([item["id"] for item in report["ids"]], ["REQ_OMITTED"])
        self.assertEqual([item["name"] for item in report["retest"]], ["check_omitted"])

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_general_parameter_default_expressions_keep_caller_revisions_and_replay(self):
        source = '''module proof;
fn seed(n: i32) -> i32 { io::println(100 * n); n }
fn value(n: i32 = seed(1)) -> i32 { n }
fn next() -> i32 { value() }
fn gate() { assert(true); }
fn main() {
    gate();
    io::println(value());
    io::println(next());
}
'''
        self.write(source)
        state = self.key_state()
        kept = self.source.with_name("revisions")
        record = self.source.with_suffix(".salrec")
        with self.live_debugger("--record", record, "--keep-sources", kept, state=state) as (child, prompt):
            prompt("b 5")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(source.replace("seed(1)", "seed(2)"))
            self.assertIn("updated function bodies", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"100\n1\n200\n2\n"), err)
        replayed = self.replays(record, kept, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout), (0, b"100\n1\n200\n2\n"), replayed.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_general_parameter_default_expressions_survive_deletion_in_an_active_native_cell(self):
        source = '''module proof;
fn seed(n: i32 = 2) -> i32 { n }
fn gate() {}
fn value(n: i32 = seed()) -> i32 { n }
fn next() -> i32 { value() }
'''
        self.write(source)
        with self.live_native_repl(self.source) as (child, console, _, _):
            console("let held: i32 = 5;\n", "held : i32")
            self.native_pause(child, ":break gate\n{ gate(); held } + value()\n", "proof::gate", 1)
            self.write(source.replace("n: i32 = 2", "n: i32").replace(" = seed()", " = seed(4)"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\n", "7")
            refused = self.native_repl_diagnostic(child, "seed()\n", b"[E_TYPE]")
            self.assertIn(b"cell:1:1: [E_TYPE]", refused)
            console("next()\n", "4")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    def test_parameter_defaults_fill_only_omitted_slots_across_modules_and_engines(self):
        self.source.with_name("codec.sal").write_text('''module codec;
export fn connect(host: &str, port: u16 = 104, timeout: f64[s] = 30[s]) -> f64[s] {
    io::println(host);
    io::println(port);
    timeout
}
''', encoding="utf-8")
        self.write('''module proof;
import codec as api;
import codec.{connect as dial};
fn trace(n: i32) -> i32 { io::println(n); n }
fn encode(first: i32, middle: i32 = 2, last: i32) -> i32 { 100 * first + 10 * middle + last }
fn report(signed: i32 = -2147483648, enabled: bool = false, label: str = "default") {
    io::println(signed);
    io::println(enabled);
    io::println(label);
}
fn main() {
    io::println(api::connect("primary", port: 11112));
    io::println(dial(host: "backup"));
    io::println(dial("test", timeout: 2[s]));
    io::println(encode(last: trace(3), first: trace(1)));
    io::println(encode(trace(4), trace(5), last: trace(6)));
    report(label: "override");
    report();
}
''')
        self.assert_engines((0, "primary\n11112\n30 s\nbackup\n104\n30 s\ntest\n104\n2 s\n"
                             "3\n1\n123\n4\n5\n6\n456\n-2147483648\nfalse\noverride\n"
                             "-2147483648\nfalse\ndefault\n", ""))
        formatted = self.fmt(b'module proof;fn score(a:i32=1,b:f64[s]=30[s],){}')
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(b"fn score(a: i32 = 1, b: f64[s] = 30[s],)", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)

    def test_parameter_defaults_fill_async_and_cpu_job_arguments(self):
        self.write('''module proof;
fn rank(first: i32 = 3, last: i32 = 7) -> i32 { 10 * first + last }
async fn send(queue: Channel<i32>, first: i32 = 3, last: i32 = 7) {
    queue.send(rank(last: last, first: first)).await;
}
async fn main() {
    let ch = channel::bounded(1);
    task::scope(async |scope| {
        scope.spawn(send(ch, last: 4));
        io::println(ch.recv().await);
        scope.spawn_parallel(rank(last: 5));
        io::println(scope.join_next().await);
    }).await;
    awaitable().await;
}
async fn awaitable(n: i32 = 8) { io::println(n); }
''')
        self.assert_engines((0, "34\n35\n8\n", ""), (), ("--job-workers", "2"))
        source = '''module proof;
fn job(text: &str = "abc") -> i32 { text::byte_len(text) }
async fn main() {
    task::scope(async |scope| {
        scope.spawn_parallel(CALL);
        io::println(scope.join_next().await);
    }).await;
}
'''
        for call, token in (("job()", "job"), ('job("abc")', '"abc"')):
            with self.subTest(call=call):
                bad = source.replace("CALL", call)
                column = bad.splitlines()[4].index(token) + 1
                self.assertIn(f":5:{column}: [E_TYPE] a CPU job requires a value parameter",
                              self.reject(bad, "E_TYPE", 5))
        self.write(source.replace("CALL", "job()").replace("&str", "str"))
        self.assert_engines((0, "3\n", ""), (), ("--job-workers", "2"))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_parameter_defaults_are_bound_to_the_mir_caller_revision(self):
        source = '''module proof;
fn value(n: i32 = 1) -> i32 { n }
fn next() -> i32 { value() }
fn gate() { io::println(0); }
fn main() {
    gate();
    io::println(value());
    io::println(next());
}
'''
        self.write(source)
        state = self.key_state()
        kept = self.source.with_name("revisions")
        record = self.source.with_suffix(".salrec")
        with self.live_debugger("--record", record, "--keep-sources", kept, state=state) as (child, prompt):
            prompt("b 4")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(source.replace(" = 1", ""))
            self.assertIn("E_TYPE", prompt("reload"))
            self.write(source.replace(" = 1", " = 2"))
            self.assertIn("updated function bodies", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"0\n1\n2\n"), err)
        replayed = self.replays(record, kept, state=state)
        self.assertEqual((replayed.returncode, replayed.stdout), (0, b"0\n1\n2\n"), replayed.stderr)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_parameter_defaults_keep_old_native_callers_and_update_new_calls(self):
        source = '''module proof;
fn value(n: i32 = 3) -> i32 { n }
fn next() -> i32 { value() }
fn gate() {}
fn outer() -> i32 { gate(); value() * 10 + next() }
fn timeout(n: f64[s] = 30[s]) -> f64[s] { n }
'''
        self.write(source)
        with self.live_native_repl(self.source) as (child, console, _, _):
            console("value()\n", "3")
            console(":type timeout()\n", "f64[s]")
            console("timeout()\n", "30 s")
            self.native_pause(child, ":break gate\nouter()\n", "proof::gate", 2)
            self.write(source.replace("n: i32 = 3", "n: i32 = 4"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\n", "34")
            console("value()\n", "4")
            console("value(n: 6)\n", "6")
            console("let held: i32 = 5;\n", "held : i32")
            self.native_pause(child, "{ gate(); held } + value()\n", "proof::gate", 1)
            self.write(source.replace("n: i32 = 3", "n: i32").replace("value()", "value(9)"))
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console(":continue\n", "9")
            refused = self.native_repl_diagnostic(child, "value()\n", b"[E_TYPE]")
            self.assertIn(b"cell:1:1: [E_TYPE] static check failed\n", refused)
            console("value(n: 6)\n", "6")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    def test_parameter_defaults_are_detected_by_git_impact(self):
        self.git("init", "-q")
        source = "module proof; fn value(n: i32 = 1) -> i32 { n } fn main() { io::println(value()); }"
        self.write(source)
        base = self.revision()
        self.write(source.replace("= 1", "= 2"))
        changed = self.revision()
        self.assertEqual([(c["kind"], c["after"]["name"]) for c in self.impact(base + ".." + changed)["changes"]],
                         [("modified", "value")])

    def test_named_arguments_route_spawned_tasks_and_cpu_jobs(self):
        self.write('''module proof;
fn trace(value: i32) -> i32 { io::println(value); value }
fn rank(first: i32, last: i32) -> i32 { 10 * first + last }
async fn send(first: i32, queue: Channel<i32>, last: i32) {
    queue.send(rank(first, last)).await;
}
async fn main() {
    let ch = channel::bounded(1);
    task::scope(async |scope| {
        scope.spawn(send(last: trace(2), first: trace(1), queue: ch));
        let received = ch.recv().await;
        io::println(received);
        scope.spawn_parallel(rank(last: trace(4), first: trace(3)));
        let joined = scope.join_next().await;
        io::println(joined);
    }).await;
}
''')
        self.assert_engines((0, "2\n1\n12\n4\n3\n34\n", ""), (), ("--job-workers", "2"))
        source = '''module proof;
fn rank(value: i32, shared: AtomicI32) -> i32 { value }
async fn main() {
    let atomic = AtomicI32::new(0);
    task::scope(async |scope| {
        scope.spawn_parallel(rank(shared: atomic, value: 3));
    }).await;
}
'''
        result = self.reject(source, "E_TYPE", 6)
        self.assertIn(":6:43: [E_TYPE] a CPU job cannot capture a shared AtomicI32", result)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_named_arguments_keep_native_direct_and_compiled_prompt_calls_consistent(self):
        self.write("module proof; fn rank(first: i32, last: i32) -> i32 { first * 10 + last }")
        cells = "rank(last: 2, first: 5)\nlet n: i32 = 6;\nrank(last: n, first: 5)\n"
        for options in ((), ("--engine", "native")):
            result = self.repl(cells, *options, self.source)
            self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "52\nn : i32\n56\n", ""))

    def test_named_arguments_affect_the_git_body_comparison(self):
        self.git("init", "-q")
        source = '''module proof;
fn rank(first: i32, last: i32) -> i32 { first * 10 + last }
fn main() { io::println(rank(last: 5, first: 2)); }
'''
        self.write(source)
        base = self.revision()
        self.write(source.replace("last: 5, first: 2", "first: 5, last: 2"))
        changed = self.revision()
        self.assertEqual([(c["kind"], c["after"]["name"]) for c in self.impact(base + ".." + changed)["changes"]],
                         [("modified", "main")])

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_named_arguments_negotiate_parameter_labels_for_mir_reload(self):
        source = '''module proof;
fn rank(first: i32, last: i32) -> i32 { first * 10 + last }
fn gate() { io::println(0); }
fn unused() { rank(last: 2, first: 5); }
fn main() {
    let choose = move |n: i32| { rank(last: 2, first: n) };
    gate();
    io::println(choose(5));
}
'''
        self.write(source)
        with self.live_debugger() as (child, prompt):
            renamed = source.replace("last", "end")
            self.write(renamed)
            self.assertIn("updated function bodies", prompt("reload"))
            prompt("b 3")
            self.assertIn("[breakpoint]", prompt("c"))
            positional = (renamed.replace("rank(end: 2, first: 5)", "rank(5, 2)")
                          .replace("rank(end: 2, first: n)", "rank(n, 2)"))
            self.write(positional)
            self.assertIn("updated function bodies", prompt("reload"))
            self.write(positional.replace("end", "last"))
            self.assertIn("type layout changed", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"0\n52\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_named_arguments_of_unreachable_spawn_allow_reload(self):
        source = '''module proof;
async fn worker(first: i32, last: i32) {}
fn gate() { io::println(0); }
async fn main() {
    gate();
    task::scope(async |scope| {
        scope.spawn(worker(last: { assert(false); 2 }, first: 1));
    }).await;
}
'''
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 3")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(source.replace("first: i32, last: i32", "last: i32, first: i32"))
            self.assertIn("updated function bodies", prompt("reload"))
            out, err = child.communicate(b"q\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b""), err)

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_named_arguments_protect_the_active_native_cell_during_reload(self):
        source = '''module proof;
fn rank(first: i32, last: i32) -> i32 { first * 10 + last }
fn gate(value: i32) -> i32 { value }
fn unused() { rank(last: 2, first: 5); }
fn wrapper(value: i32) -> i32 { gate(value); rank(last: 2, first: value) }
'''
        self.write(source)
        with self.live_native_repl(self.source) as (child, console, _, _):
            console("let n: i32 = 2;\n", "n : i32")
            self.native_pause(child, ":break gate\nrank(last: n, first: gate(5))\n", "proof::gate", 1)
            self.write(source.replace("first: i32, last: i32", "last: i32, first: i32"))
            refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"named argument parameters changed", refused)
            console(":continue\n", "52")
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            console("rank(last: 2, first: 5)\n", "52")
            self.native_pause(child, "wrapper(5)\n", "proof::gate", 2)
            self.write(source)
            refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
            self.assertIn(b"named argument parameters changed", refused)
            console(":continue\n", "52")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    def test_vector_shared_iteration_in_loaded_repl_functions(self):
        self.write('''module work;
fn sum() -> i32 {
    var values = Vec::<i32>::new();
    values.push(5);
    values.push(8);
    var result: i32 = 0;
    for value in &values { result += value; }
    result
}
''')
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for args in modes:
            with self.subTest(args=args):
                result = self.repl("sum()\n", *args, self.source)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "13\n", ""))

    def test_vector_remove_in_loaded_repl_functions(self):
        self.write('''module work;
fn take() -> i32 {
    var values = Vec::<i32>::new();
    values.push(5);
    values.push(8);
    values.remove(0) * 10 + values.len()
}
''')
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for args in modes:
            with self.subTest(args=args):
                result = self.repl("take()\n", *args, self.source)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "51\n", ""))

    def test_vector_retain_in_loaded_repl_functions(self):
        self.write('''module work;
fn retained() -> i32 {
    var values = Vec::<i32>::new();
    for n in 1..=3 { values.push(n); }
    values.retain(|n| n >= 2);
    values.remove(0) * 10 + values.len()
}
''')
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for args in modes:
            with self.subTest(args=args):
                result = self.repl("retained()\n", *args, self.source)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "21\n", ""))

    def test_shared_methods_use_the_nominal_receiver_without_moving_in_every_engine(self):
        asset = self.source.with_name("assets.sal")
        asset.write_text('''module assets;
export struct Volume {
    dimensions: i32;
    fn internal(&self) -> i32 { self.dimensions }
    export fn dims(&self, add: i32 = 1) -> i32 { self.internal() + add }
    export fn new(n: i32) -> Volume { Volume { dimensions: n } }
    ~Volume() { io::println(self.dimensions + 100); }
}
''', encoding="utf-8")
        self.write('''module work;
import assets as asset;
import assets.{Volume as Viewed};
struct Other { fn dims(&self) -> i32 { 20 } }
struct Wrap { values: [Viewed; 1]; }
fn read(value: &Viewed) -> i32 { value.dims(add: 3) }
fn main() {
    let volume = asset::Volume::new(7);
    assert(volume.dims() == 8);
    let wrapper = Wrap { values: [asset::Volume::new(9)] };
    io::println(wrapper.values[0].dims(add: read(&volume)));
    let n = asset::Volume::new(5).dims(add: 0);
    io::println(n + (Other {}).dims());
}
''')
        self.assert_engines((0, "19\n105\n25\n109\n107\n", ""))
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        index = json.loads(inspected.stdout)
        method = next(symbol for symbol in index["symbols"] if symbol["name"] == "dims")
        self.assertIn("(&self)", method["detail"])
        start = method["selectionRange"]["start"]["character"]
        self.assertEqual(method["selectionRange"]["end"]["character"], start + len("dims"))
        definitions = [item["definition"] for item in index["occurrences"]
                       if "definition" in item and item.get("detail") == "dims -> i32"]
        self.assertEqual(len(definitions), 4)
        self.assertEqual({index["definitionSources"][str(d["source"])]["path"] for d in definitions}, {"assets.sal"})
        formatted = invoke("fmt", asset)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""), formatted)
        self.assertIn("fn dims(&self, add: i32 = 1)", formatted.stdout)
        asset.write_text(formatted.stdout, encoding="utf-8")
        self.assertEqual(invoke("fmt", "--check", asset).returncode, 0)

    def test_mutable_receiver_changes_fields_and_supports_disjoint_reborrows(self):
        self.modules({"assets.sal": '''module assets;
export struct Dial {
    amount: i32;
    label: String;
    export fn new(n: i32) -> Dial { Dial { amount: n, label: String::from("old") } }
    export fn read(&self) -> i32 { self.amount }
    export fn rename(&mut self, label: String) { self.label = label; }
    export fn label_bytes(&self) -> i32 { text::byte_len(self.label) }
    export fn add(&mut self, step: i32 = 2) pre(step > 0) post(self.amount > 0) {
        self.amount += step;
    }
}
'''})
        self.write('''module work;
import assets.{Dial};
struct Setup {
    left: Dial;
    right: Dial;
    log: Vec<i32>;
    fn read(&self) -> i32 { self.left.read() }
    fn update(&mut self) {
        self.left.add(observe(&self.right));
        self.right.add(step: 3);
        self.left.rename(String::from("next!"));
        self.log.push(self.read());
        for n in &self.log { self.right.add(step: n); }
        self.log.retain(|n| n > 0);
    }
}
fn observe(dial: &Dial) -> i32 { dial.read() }
fn main() {
    var setup = Setup { left: Dial::new(4), right: Dial::new(6), log: Vec::<i32>::new() };
    setup.update();
    setup.left.add();
    io::println(setup.left.read());
    io::println(setup.right.read());
    io::println(setup.left.label_bytes());
    io::println(setup.log.len());
}
''')
        self.assert_engines((0, "12\n19\n5\n1\n", ""))
        asset = self.source.with_name("assets.sal")
        formatted = invoke("fmt", asset)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.assertIn("fn add(&mut self, step: i32 = 2)", formatted.stdout)

    def test_mutable_receiver_in_loaded_repl_functions(self):
        self.write('''module work;
struct Dial {
    value: i32;
    fn advance(&mut self) { self.value += 2; }
    fn read(&self) -> i32 { self.value }
}
struct Box {
    dial: Dial;
    fn advance(&mut self) { self.dial.advance(); }
}
fn amount() -> i32 {
    var box = Box { dial: Dial { value: 5 } };
    box.advance();
    box.dial.read() + box.dial.value
}
''')
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for args in modes:
            with self.subTest(args=args):
                result = self.repl("amount()\n{ var dial = Dial { value: 20 }; dial.advance(); dial.read(); dial.value }\n",
                                   *args, self.source)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "14\n22\n", ""))

    def test_owned_receiver_transfers_a_binding_temporary_and_owned_field(self):
        self.modules({"tokens.sal": '''module tokens;
export struct Token {
    export value: i32;
    export fn new(value: i32) -> Token { Token { value: value } }
    export fn take(self, add: i32 = 1) -> i32 {
        if add == 0 { return self.value; }
        self.value + add
    }
    export fn pass(self) -> Token { self }
    ~Token() { io::println(self.value + 100); }
}
'''})
        self.write('''module sample;
import tokens.{Token};
struct Pair { token: Token; other: Token; }
fn main() {
    let item = Token::new(1);
    io::println(item.pass().take());
    io::println(Token::new(5).take(add: 0));
    let pair = Pair { token: Token::new(7), other: Token::new(9) };
    io::println(pair.token.take(add: 3));
    io::println(pair.other.value);
}
''')
        self.assert_engines((0, "101\n2\n105\n5\n107\n10\n9\n109\n", ""))
        asset = self.source.with_name("tokens.sal")
        inspected = invoke("inspect", asset)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        method = next(symbol for symbol in json.loads(inspected.stdout)["symbols"] if symbol["name"] == "take")
        self.assertIn("(self, add: i32)", method["detail"])
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        methods = [item for item in json.loads(inspected.stdout)["occurrences"] if item.get("detail") == "take -> i32"]
        self.assertEqual(len(methods), 3)
        self.assertTrue(all("definition" in item for item in methods), methods)
        formatted = invoke("fmt", asset)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.assertIn("fn take(self, add: i32 = 1)", formatted.stdout)

    def test_async_owned_receiver_survives_suspension_and_cleans_up_on_cancellation(self):
        self.write('''module sample;
struct Token {
    label: str;
    async fn pass(self) -> Token {
        time::sleep_until(1).await;
        return self;
    }
    async fn close(self) -> Result<void> {
        io::println(self.label);
        time::sleep_until(10).await;
    }
    async fn unused(self, n: i32) { io::println(n); }
    ~Token() { trace::audit(self.label); }
}
struct Pair { token: Token; sibling: i32; }
async fn argument() -> i32 { time::sleep_until(10).await; 7 }
async fn main() {
    let original = Token { label: "returned" };
    let returned = original.pass().await;
    io::println(returned.label);
    let pair = Pair { token: Token { label: "method body" }, sibling: 8 };
    let body_done = task::timeout_at(2, async |s| { let _ = pair.token.close().await; }).await;
    io::println(body_done);
    io::println(pair.sibling);
    let pending = Token { label: "pending receiver" };
    let arg_done = task::timeout_at(3, async |s| { pending.unused(argument().await).await; }).await;
    io::println(arg_done);
    let _ = (Token { label: "completed" }).close().await;
}
''')
        self.assert_engines((0, "returned\nmethod body\nfalse\n8\nfalse\ncompleted\n",
                             "audit:method body\naudit:pending receiver\naudit:completed\naudit:returned\n"),
                            schedule=("--schedule", "deadline-first"))

    def test_owned_receiver_in_loaded_repl_functions(self):
        self.write('''module sample;
struct Token {
    n: i32;
    fn take(self) -> i32 { self.n }
}
fn direct() -> i32 { (Token { n: 2 }).take() }
''')
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for args in modes:
            with self.subTest(args=args):
                result = self.repl("direct()\n{ let token = Token { n: 3 }; token.take() }\n", *args, self.source)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "2\n3\n", ""))
        self.write('''module sample;
struct Token {
    n: i32;
    async fn take(self) -> i32 { time::sleep_until(1).await; self.n }
}
''')
        result = self.repl("(Token { n: 5 }).take().await\n", self.source)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "5\n", ""))

    def test_async_shared_receiver_survives_nested_await_and_retains_its_owner(self):
        self.modules({"meters.sal": '''module meters;
export struct Meter {
    value: i32;
    export fn new(n: i32) -> Meter { Meter { value: n } }
    export fn instant(&self) -> i32 { self.value }
    export async fn read(&self, add: i32 = 1) -> i32 pre(self.value > 0) post(r: r > 0) {
        let before = self.instant();
        time::sleep_until(time::now() + 1).await;
        before + self.instant() + add
    }
    export async fn twice(&self) -> i32 { self.read().await + self.read().await }
    ~Meter() { io::println(self.value + 100); }
}
'''})
        self.write('''module sample;
import meters.{Meter};
struct Setup {
    meter: Meter;
    sibling: Counter;
}
struct Counter {
    value: i32;
    fn adjust(&mut self) -> i32 { self.value += 1; self.value }
}
async fn argument() -> i32 { time::sleep_until(time::now() + 1).await; 2 }
async fn main() {
    let meter = Meter::new(5);
    io::println(meter.read(add: argument().await).await);
    io::println(meter.instant());
    var setup = Setup { meter: Meter::new(8), sibling: Counter { value: 1 } };
    io::println(setup.meter.read(setup.sibling.value).await);
    io::println(setup.meter.read(setup.sibling.adjust()).await);
    io::println((Setup { meter: Meter::new(7), sibling: Counter { value: 0 } }).meter.twice().await);
}
''')
        self.assert_engines((0, "12\n5\n17\n18\n30\n107\n108\n105\n", ""))
        inspected = invoke("inspect", self.source.with_name("meters.sal"))
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        method = next(symbol for symbol in json.loads(inspected.stdout)["symbols"] if symbol["name"] == "read")
        self.assertIn("async fn Meter::read(&self, add: i32)", method["detail"])

    def test_async_shared_receiver_releases_borrow_after_cancel_or_argument_exit(self):
        self.write('''module sample;
struct Local {
    label: str;
    ~Local() { trace::audit(self.label); }
}
struct Guard {
    label: str;
    async fn park(&self, n: i32 = 0) {
        let local = Local { label: "callee" };
        io::println(self.label);
        time::sleep_until(9).await;
        io::println(n);
    }
    fn finish(self) -> str { self.label }
    ~Guard() { trace::audit(self.label); }
}
struct Pair { guard: Guard; }
async fn side() -> i32 { time::sleep_until(9).await; 7 }
async fn leave(early: bool, guard: Guard) {
    guard.park(if early { return; } else { 3 }).await;
}
async fn main() {
    let shared = Guard { label: "still owned" };
    let called = task::timeout_at(1, async |s| { shared.park().await; }).await;
    io::println(called);
    io::println(shared.finish());
    let pending = task::timeout_at(2, async |s| {
        (Pair { guard: Guard { label: "temporary" } }).guard.park(side().await).await;
    }).await;
    io::println(pending);
    leave(true, Guard { label: "early argument" }).await;
}
''')
        self.assert_engines((0, "still owned\nfalse\nstill owned\nfalse\n",
                             "audit:callee\naudit:still owned\naudit:temporary\naudit:early argument\n"),
                            schedule=("--schedule", "deadline-first"))

    def test_async_shared_receiver_repl_keeps_owner_between_cells(self):
        self.write('''module sample;
struct Token {
    n: i32;
    async fn read(&self) -> i32 { time::sleep_until(1).await; self.n }
    fn consume(self) -> i32 { self.n }
}
''')
        result = self.repl("let token = Token { n: 5 }\ntoken.read().await\ntoken.read().await\ntoken.consume()\n", self.source)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "token : Token\n5\n5\n5\n", ""))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_async_shared_receiver_reload_blocks_live_method_and_preserves_its_signature(self):
        source = '''module sample;
struct Meter {
    n: i32;
    async fn read(&self) -> i32 {
        time::sleep_until(1).await;
        self.n + 1
    }
}
async fn main() {
    let first = Meter { n: 2 };
    io::println(first.read().await);
    let second = Meter { n: 4 };
    io::println(second.read().await);
}
'''
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 6")
            prompt("b 12")
            self.assertIn("Meter::read", prompt("c"))
            self.write(source.replace("read(&self)", "read(self)"))
            self.assertIn("type layout changed", prompt("reload"))
            self.write(source.replace("self.n + 1", "self.n + 5"))
            self.assertIn("live or queued future", prompt("reload"))
            self.assertIn(":12:", prompt("c"))
            self.assertIn("updated function bodies", prompt("reload"))
            self.assertIn("Meter::read", prompt("c"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"3\n9\n"), err)

    def test_async_shared_structure_parameters_wait_in_place_in_every_engine(self):
        # 8.5의 1차 규칙: 대여를 품은 퓨처는 만든 자리에서 곧바로 기다린다. 수신자가 아닌
        # 공유 구조체 매개변수도 같은 규칙으로 받는다. 다른 모듈의 함수, 이미 빌린 매개변수의
        # 재전달, 필드 대여, 뒤 인자의 대기와 같은 장소의 반복 대여를 세 실행기에서 대조한다.
        self.modules({"clients.sal": '''module clients;
export struct Client {
    export base: i32;
    export async fn find(&self, n: i32) -> i32 { time::sleep_until(time::now() + 1).await; self.base + n }
    ~Client() { io::println(self.base + 1000); }
}
export async fn fetch(client: &Client, extra: i32) -> i32 {
    let first = client.find(extra).await;
    time::sleep_until(time::now() + 1).await;
    first + client.base
}
'''})
        self.write('''module sample;
import clients;
import clients.{Client};
struct Pair { client: Client; count: i32; }
async fn bump() -> i32 { time::sleep_until(time::now() + 1).await; 2 }
async fn twice(client: &Client) -> i32 {
    clients::fetch(client, 1).await + clients::fetch(client, bump().await).await
}
async fn main() {
    let client = Client { base: 10 };
    io::println(clients::fetch(&client, bump().await).await);
    io::println(twice(&client).await);
    let pair = Pair { client: Client { base: 20 }, count: 1 };
    io::println(clients::fetch(&pair.client, pair.count + bump().await).await);
    io::println(pair.count);
    io::println(time::now());
    io::println(client.base);
}
''')
        self.assert_engines((0, "22\n43\n43\n1\n11\n10\n1020\n1010\n", ""))
        inspected = invoke("inspect", self.source.with_name("clients.sal"))
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        fetch = next(symbol for symbol in json.loads(inspected.stdout)["symbols"] if symbol["name"] == "fetch")
        self.assertIn("async fn fetch(client: &Client, extra: i32)", fetch["detail"])

        # 내장 보호 타입도 같은 규칙으로 빌려주고 그대로 재전달한다. 값을 만들 수 없으므로 검사만 한다.
        self.write('''module sample;
async fn lookup(id: &PatientId, n: i32) -> i32 { time::sleep_until(1).await; n }
async fn forward(id: &PatientId) -> i32 { lookup(id, 1).await + lookup(id, 2).await }
async fn owned(id: PatientId) -> i32 { lookup(&id, 3).await + forward(&id).await }
fn main() {}
''')
        checked = invoke("check", self.source)
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))

        self.write('''module sample;
struct Meter { value: i32; ~Meter() { io::println(self.value + 100); } }
async fn read(m: &Meter, add: i32) -> i32 { time::sleep_until(time::now() + 1).await; m.value + add }
''')
        result = self.repl("let m = Meter { value: 5 }\nread(&m, 2).await\nread(&m, 3).await\nm.value\n", self.source)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "m : Meter\n7\n8\n5\n105\n", ""))

    def test_async_shared_structure_parameter_keeps_owner_after_cancel_or_panic(self):
        self.write('''module sample;
struct Local {
    label: str;
    ~Local() { trace::audit(self.label); }
}
struct Guard {
    label: str;
    fn finish(self) -> str { self.label }
    ~Guard() { trace::audit(self.label); }
}
async fn park(guard: &Guard, n: i32 = 0) {
    let local = Local { label: "callee" };
    io::println(guard.label);
    time::sleep_until(9).await;
    io::println(n);
}
async fn side() -> i32 { time::sleep_until(9).await; 7 }
async fn main() {
    let shared = Guard { label: "still owned" };
    let called = task::timeout_at(1, async |s| { park(&shared).await; }).await;
    io::println(called);
    io::println(shared.finish());
    let other = Guard { label: "argument wait" };
    let pending = task::timeout_at(2, async |s| { park(&other, side().await).await; }).await;
    io::println(pending);
}
''')
        self.assert_engines((0, "still owned\nfalse\nstill owned\nfalse\n",
                             "audit:callee\naudit:still owned\naudit:argument wait\n"),
                            schedule=("--schedule", "deadline-first"))
        declarations = '''module sample;
struct Guard {
    label: str;
    ~Guard() { trace::audit(self.label); }
}
async fn read(guard: &Guard, n: i32) {
    let inside = Guard { label: "callee" };
    time::sleep_until(1).await;
    assert(n > 0);
}
fn bad(n: i32) -> i32 { 8 / n }
'''
        for argument, line, site, message, drops in (
                ("bad(0)", 11, "/", "i32 division by zero", "audit:borrowed\naudit:caller\n"),
                ("0", 9, "assert", "assertion failed", "audit:callee\naudit:borrowed\naudit:caller\n")):
            with self.subTest(argument=argument):
                source = declarations + f'''async fn main() {{
    let caller = Guard {{ label: "caller" }};
    let borrowed = Guard {{ label: "borrowed" }};
    read(&borrowed, {argument}).await;
}}
'''
                self.write(source)
                column = source.splitlines()[line - 1].index(site) + 1
                self.assert_engines((1, "", drops + f"{self.source}:{line}:{column}: [E_RUNTIME] {message}\n"))

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_async_shared_structure_parameter_reload_preserves_the_borrow_in_its_signature(self):
        source = '''module sample;
struct Meter { n: i32; }
async fn read(m: &Meter) -> i32 {
    time::sleep_until(1).await;
    m.n + 1
}
async fn main() {
    let first = Meter { n: 2 };
    io::println(read(&first).await);
    let second = Meter { n: 4 };
    io::println(read(&second).await);
}
'''
        self.write(source)
        with self.live_debugger() as (child, prompt):
            prompt("b 5")
            prompt("b 11")
            self.assertIn("read", prompt("c"))
            self.write(source.replace("read(m: &Meter)", "read(m: Meter)").replace("&first", "first")
                       .replace("&second", "second"))
            self.assertIn("type layout changed", prompt("reload"))
            self.write(source.replace("m.n + 1", "m.n + 5"))
            self.assertIn("live or queued future", prompt("reload"))
            self.assertIn(":11:", prompt("c"))
            self.assertIn("updated function bodies", prompt("reload"))
            self.assertIn("read", prompt("c"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"3\n9\n"), err)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_shared_method_reload_preserves_the_receiver_interface(self):
        source = '''module sample;
struct Volume { value: i32; fn dims(&self) -> i32 { self.value + 1 } }
fn inspect() -> i32 { var volume = Volume { value: 5 }; volume.dims() }
fn main() { io::println(inspect()); }
'''
        static = (source.replace("dims(&self)", "dims(v: &Volume)").replace("self.value", "v.value")
                  .replace("volume.dims()", "Volume::dims(&volume)"))
        exclusive = source.replace("dims(&self)", "dims(&mut self)")
        owned = source.replace("dims(&self)", "dims(self)")
        changed = source.replace("self.value + 1", "self.value + 4")
        self.write(source)
        with self.live_debugger() as (child, prompt):
            self.write(static)
            self.assertIn("type layout changed", prompt("reload"))
            self.write(exclusive)
            self.assertIn("type layout changed", prompt("reload"))
            self.write(owned)
            self.assertIn("type layout changed", prompt("reload"))
            self.write(changed)
            self.assertIn("updated function bodies", prompt("reload"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"9\n"), err)
        if sys.platform in ("darwin", "linux"):
            self.write(source)
            with self.live_native_repl(self.source) as (child, console, _, _):
                self.native_pause(child, ":break Volume::dims\ninspect()\n", "sample::Volume::dims", 2)
                self.write(static)
                rejected = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
                self.assertIn(b"interface", rejected)
                self.write(exclusive)
                rejected = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
                self.assertIn(b"interface", rejected)
                self.write(owned)
                rejected = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
                self.assertIn(b"interface", rejected)
                self.write(changed)
                self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
                console(":continue\n", "9")
                out, err = child.communicate(timeout=12)
            self.assertEqual((child.returncode, out, err), (0, b"", b""))

    def test_custom_result_errors_survive_repl_cells_and_keep_nested_local_types(self):
        self.write('''module proof;
struct Failure { code: i32; }
struct Other { code: i32; }
fn first() -> Result<i32, Failure> { Result::Err(Failure { code: 3 }) }
fn second() -> Result<i32, Other> { Result::Err(Other { code: 7 }) }
''')
        session = ("let left = first()\nlet right = second()\n"
                   "match left { Result::Ok(v) => v, Result::Err(e) => e.code }\n"
                   "match right { Result::Ok(v) => v, Result::Err(e) => e.code }\n")
        result = self.repl(session, self.source)
        self.assertEqual((result.returncode, result.stdout, result.stderr),
                         (0, "left : Result<i32, Failure>\nright : Result<i32, Other>\n3\n7\n", ""))
        if sys.platform in ("darwin", "linux"):
            # 네이티브 프롬프트는 소유 값을 셀 안에서 쓰되 셀 사이에는 복사 타입만 보관한다.
            native = self.repl(":type first()\nmatch first() { Result::Ok(v) => v, Result::Err(e) => e.code }\n"
                               "match second() { Result::Ok(v) => v, Result::Err(e) => e.code }\n",
                               "--engine", "native", self.source)
            self.assertEqual((native.returncode, native.stdout, native.stderr),
                             (0, "Result<i32, Failure>\n3\n7\n", ""))
        result = self.repl("let kept = { struct Local; let inner: Result<i32, Local> = Result::Err(Local {}); "
                           "let nested: Result<Result<i32, Local>, Local> = Result::Ok(inner); nested }\n"
                           "match kept { Result::Ok(Result::Err(_)) => 5, _ => 0 }\n:reset\n2\n")
        self.assertEqual((result.returncode, result.stderr), (0, ""), result)
        self.assertEqual(result.stdout.splitlines()[-2:], ["5", "2"])

    def test_bare_result_constructors_use_return_binding_and_argument_context(self):
        self.write('''module sample;
enum Issue { Bad(i32) }
struct Sample { value: Result<u8, Issue>; }
fn value(ok: bool) -> Result<u8, Issue> {
    if ok { return Ok(7); }
    Err(Issue::Bad(11))
}
fn print_value(result: Result<u8, Issue> = Ok(8)) {
    match result {
        Result::Ok(byte) => io::println(byte),
        Result::Err(Issue::Bad(n)) => io::println(n),
    };
}
fn skip() -> Result<void, Issue> { Ok() }
fn main() {
    print_value(value(true));
    print_value(value(false));
    print_value();
    print_value(result: Ok(9));
    let bad: Result<u8, Issue> = Err(Issue::Bad(12));
    print_value(bad);
    let item = Sample { value: Ok(6) };
    print_value(item.value);
    let batch: [Result<u8, Issue>; 2] = [Ok(4), Err(Issue::Bad(13))];
    for row in batch { print_value(row); }
    match skip() { Result::Ok => io::println(14), Result::Err(_) => assert(false) };
}
''')
        self.assert_engines((0, "7\n11\n8\n9\n12\n6\n4\n13\n14\n", ""))
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        occurrences = json.loads(inspected.stdout)["occurrences"]
        variants = [item for item in occurrences if item.get("detail") in
                    ("Ok -> Result<u8, Issue>", "Err -> Result<u8, Issue>")]
        self.assertEqual(len(variants), 7)
        self.assertTrue(all("definition" not in item for item in variants), variants)
        self.assertIn("Ok -> Result<void, Issue>", [item.get("detail") for item in occurrences])
        formatted = invoke("fmt", self.source)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn("return Ok(7);", formatted.stdout)
        self.assertIn("Err(Issue::Bad(11))", formatted.stdout)

    def test_bare_result_constructors_preserve_named_functions_closures_and_imports(self):
        self.modules({"ops.sal": '''module ops;
export fn make(n: u8) -> Result<u8> { Result::Ok(n) }
'''})
        self.write('''module sample;
import ops.{make as Err};
fn Ok(n: i32) -> i32 { n + 10 }
fn report(value: Result<u8>) {
    match value { Result::Ok(n) => io::println(n), Result::Err(_) => assert(false) };
}
fn callable() -> Result<u8> {
    let Ok = |n: u8| -> Result<u8> { Result::Ok(n) };
    Ok(4)
}
fn scoped() -> Result<u8> {
    fn Ok(n: u8) -> Result<u8> { Result::Ok(n) }
    Ok(5)
}
fn main() {
    io::println(Ok(n: 2));
    report(Err(n: 3));
    report(callable());
    report(scoped());
    report(Result::Ok(6));
}
''')
        self.assert_engines((0, "12\n3\n4\n5\n6\n", ""))
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        occurrences = json.loads(inspected.stdout)["occurrences"]
        imported = next(item for item in occurrences if item.get("detail") == "Err -> Result<u8>")
        self.assertIn("definition", imported)

    def test_result_patterns_and_unit_success_navigation_format_and_repl(self):
        source = '''module sample;
enum Issue { Broken(i32) }
fn plain() -> Result<void, Issue> { Ok(()) }
fn code(result: Result<void, Issue>) -> i32 {
    match result { Ok(()) => 4, Err(Issue::Broken(n)) => n }
}
'''
        self.write(source)
        result = invoke("inspect", self.source)
        self.assertEqual(result.returncode, 0, result.stderr)
        variants = [entry for entry in json.loads(result.stdout)["occurrences"]
                    if entry.get("detail") in ("Result::Ok", "Result::Err")]
        self.assertEqual([entry["detail"] for entry in variants], ["Result::Ok", "Result::Err"])
        for entry, word in zip(variants, ("Ok", "Err")):
            self.assertNotIn("definition", entry)
            span = entry["range"]
            self.assertEqual(span["start"]["line"], 4)
            self.assertEqual(source.splitlines()[4][span["start"]["character"]:span["end"]["character"]], word)
        formatted = invoke("fmt", self.source)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn("Ok(()) => 4", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", self.source).stdout, formatted.stdout)
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for args in modes:
            with self.subTest(args=args):
                run = self.repl("code(Ok(()))\ncode(Err(Issue::Broken(9)))\ncode(plain())\n", *args, self.source)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "4\n9\n4\n", ""))

    def test_result_patterns_navigate_the_checked_builtin_or_nominal_owner(self):
        source = '''module sample;
enum Result { Ok, Err(i32) }
enum Issue { Broken }
fn builtin(value: Result<void, Issue>) -> i32 {
    match value { Result::Ok(()) => 4, Result::Err(_) => 0 }
}
fn nominal(value: Result) -> i32 {
    match value { Result::Ok => 6, Result::Err(n) => n }
}
'''
        self.write(source)
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        index = json.loads(inspected.stdout)
        names = ["Result", "Ok", "Result", "Err"]
        for row in (4, 7):
            pieces = []
            for entry in index["occurrences"]:
                start = entry["range"]["start"]
                if start["line"] != row:
                    continue
                end = entry["range"]["end"]
                name = source.splitlines()[row][start["character"]:end["character"]]
                if name in names:
                    pieces.append((name, entry))
            self.assertEqual([name for name, _ in pieces], names)
            for name, occurrence in pieces:
                if row == 4:
                    self.assertNotIn("definition", occurrence)
                    self.assertNotIn("symbol", occurrence)
                    self.assertEqual(occurrence["detail"], "Result" if name == "Result" else "Result::" + name)
                else:
                    symbol = index["symbols"][occurrence["symbol"]]
                    self.assertEqual((symbol["name"], symbol["selectionRange"]["start"]["line"]), (name, 1))

    def test_bare_result_constructors_run_in_ast_and_native_repl_contexts(self):
        self.write('''module sample;
enum Issue { Failed(i32) }
fn code(result: Result<i32, Issue>) -> i32 {
    match result { Result::Ok(n) => n, Result::Err(Issue::Failed(n)) => n }
}
''')
        commands = "code(Ok(12))\ncode(Err(Issue::Failed(34)))\n"
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for args in modes:
            with self.subTest(args=args):
                run = self.repl(commands, *args, self.source)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "12\n34\n", ""))

    def test_nominal_result_local_markers_survive_repl_cells_and_reset(self):
        value = "{ struct Local; let result: Result<Local> = Result::Ok(Local {}); result }"
        first = "match kept { Result::Ok(payload) => 7, Result::Err(_) => 0 }"
        commands = [f":type {value}", f"let kept = {value};", ":type kept", first, ":reset",
                    f"let wrapped = [{value}];", ":type wrapped", "wrapped.len()"]
        run = self.repl("\n".join(commands) + "\n")
        self.assertEqual((run.returncode, run.stderr), (0, ""), run)
        output = run.stdout.splitlines()
        self.assertTrue(output[0].startswith("Result<"), output)
        self.assertEqual(output[1:4], [f"kept : {output[2]}", output[2], "7"], output)
        self.assertTrue(output[2].startswith("Result<"), output)
        self.assertTrue(output[-2].startswith("[Result<"), output)
        self.assertEqual(output[-1], "1", output)

    def test_option_patterns_and_values_preserve_their_distinct_name_lookup(self):
        self.modules({"helpers.sal": '''module helpers;
export fn Some(n: i32) -> i32 { n + 3 }
'''})
        source = '''module sample;
import helpers.{Some};
enum Option { Some(i32), None }
fn none() -> i32? { None }
fn nominal() -> Option { Option::Some(1) }
fn cells() {
    let None = Cell::new(8);
    let local = move |input: i32| { if let None = input { None } else { 0 } };
    io::println(local(9));
    let captured = move |input: i32?| {
        if let None = input { let alias = &None; alias.get() } else { 0 }
    };
    io::println(captured(none()));
}
fn main() {
    let None: i32 = 6;
    let choose = move |input: i32?| { if let None = input { None } else { 0 } };
    io::println(choose(none()));
    let local = |input: i32| -> i32 { if let None = input { None } else { 0 } };
    io::println(local(7));
    match nominal() { Option::Some(n) => io::println(Some(n)), Option::None => assert(false) };
    cells();
}
'''
        self.write(source)
        self.assert_engines((0, "6\n7\n4\n9\n8\n", ""))
        checked = invoke("inspect", self.source)
        self.assertEqual(checked.returncode, 0, checked.stderr)
        entries = [entry for entry in json.loads(checked.stdout)["occurrences"] if entry.get("detail") == "Option::None"]
        lines = source.splitlines()
        self.assertEqual(len(entries), 2, entries)
        row = next(i for i, line in enumerate(lines) if "let choose" in line)
        chosen = next(entry for entry in entries if entry["range"]["start"]["line"] == row)
        self.assertEqual(chosen["range"]["start"], {"line": row, "character": lines[row].index("None")})
        self.assertNotIn("symbol", chosen)

    def test_option_in_repl_preserves_nominal_declarations_and_checked_nested_patterns(self):
        value = "{ struct Mark; let value: Mark?? = Some(None); value }"
        commands = (f"let left = {value}\nlet peer = {value}\n"
                    "match left { Some(None) => 4, Some(Some(_)) => 0, None => 0 }\n"
                    "match peer { Some(None) => 5, Some(Some(_)) => 0, None => 0 }\n")
        run = self.repl(commands)
        self.assertEqual((run.returncode, run.stderr), (0, ""), run)
        self.assertEqual(run.stdout.splitlines()[-2:], ["4", "5"])
        failed = self.repl(f"let left = {value}\nlet peer = {value}\nif true {{ left }} else {{ peer }}\n")
        self.assertEqual((failed.returncode, failed.stderr), (0, "cell:1:23: [E_TYPE] static check failed\n"))
        self.write('''module sample;
fn code(x: i32?) -> i32 { match x { Some(n) => n, None => 0 } }
''')
        if sys.platform in ("darwin", "linux"):
            native = self.repl("code(Some(8))\ncode(None)\n", "--engine", "native", self.source)
            self.assertEqual((native.returncode, native.stdout, native.stderr), (0, "8\n0\n", ""))

    def test_pipe_reuses_call_order_named_arguments_defaults_and_optional_suppression(self):
        self.modules({
            "steps.sal": """module steps;
export fn encode(input: i32, delta: i32 = 4) -> i32 { input * 10 + delta }
""",
        })
        self.write("""module proof;
import steps as selected;
import steps.{encode as encode_again};
struct Offset {
    value: i32;
    fn apply(&self, a: i32, b: i32) -> i32 { self.value + a + b }
    fn add<T>(&self, value: T) -> T { value }
}
struct Tree { step: Offset?; }
fn visit(n: i32) -> i32 { io::println(n); n }
fn make() -> Offset { io::println(1); Offset { value: 10 } }
fn count(input: Range<i32>) -> i32 {
    var n: i32 = 0;
    for ignored in input { n += 1; }
    n
}
fn local(value: i32) -> Result<i32> { Ok(value + 6) }
fn optional(step: Tree?) -> i32? {
    visit(7) |> step?.step?.apply(b: visit(8))
}
fn question() -> Result<i32> { Ok((3 |> local())?) }
fn main() {
    io::println(visit(2)|>make().apply(b:visit(3)));
    io::println(2 + 3 |> selected::encode() |> encode_again(delta: 7));
    io::println(0..=4 |> count());
    var n: i32 = 0;
    n = 2 |> selected::encode();
    io::println(n);
    let offset = Offset { value: 0 };
    io::println(3 |> offset.add::<i32>());
    io::println(3 |> (|x: i32| x + 1)());
    io::println((false || true) |> (|x: bool| x)());
    io::println(match (3 as i32) { 1 | 3 => true, _ => false });
    io::println(optional(None) ?? 40);
    io::println(optional(Some(Tree { step: None })) ?? 50);
    io::println(optional(Some(Tree { step: Some(offset) })) ?? 60);
    if let Ok(answer) = question() { io::println(answer); }
}
""")
        expected = (0, "1\n2\n3\n15\n547\n5\n24\n3\n4\ntrue\ntrue\n40\n50\n7\n8\n15\n9\n", "")
        self.assert_engines(expected)
        formatted = self.fmt(self.source.read_bytes())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertIn(b"visit(2) |> make().apply(b: visit(3))", formatted.stdout)
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines(expected)
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        self.assertIn("apply", inspected.stdout)
        self.assertIn("encode_again", inspected.stdout)

    def test_pipe_uses_real_task_scope_and_timeout_arguments(self):
        source = """module proof;
fn deadline() -> i32 { io::println("deadline"); 1 }
async fn park() { time::sleep_until(3).await; io::println("scope"); }
async fn main() {
    let done = (deadline() |> task::timeout_at(async |s| {
        time::sleep_until(2).await;
        io::println("late");
    })).await;
    io::println(done);
    (async |s| { s.spawn(park()); } |> task::scope()).await;
    let now = (async |n: i32| { n })(5).await;
    io::println((now |> task::timeout_at(async |s| {})).await);
}
"""
        expected = (0, "deadline\nfalse\nscope\ntrue\n", "")
        self.write(source)
        self.assert_engines(expected)
        formatted = self.fmt(self.source.read_bytes())
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
        self.write(formatted.stdout.decode())
        self.assert_engines(expected)
        self.write(source.replace("(deadline() |> task::timeout_at(async", "task::timeout_at(deadline(), async")
                   .replace("})).await;", "}).await;", 1)
                   .replace("(async |s| { s.spawn(park()); } |> task::scope()).await;",
                            "task::scope(async |s| { s.spawn(park()); }).await;")
                   .replace("(now |> task::timeout_at(async |s| {})).await",
                            "task::timeout_at(now, async |s| {}).await"))
        self.assert_engines(expected)

        for body, message in (
            ("let _ = 1 |> task::scope();", "requires 'async |name| { ... }'"),
            ("1 |> task::scope(async |s| {});", "already has a body"),
            ("let _ = 1 |> task::timeout_at(2, async |s| {});", "already has a deadline"),
            ("let _ = 1 |> task::timeout_at(async |s| {}).await;", "must be the final pipe target"),
            ("let _ = 1 |> task::timeout_at(2, async |s| {}).await;", "must end with a call"),
            ("let _ = (async |s| {}) |> task::scope();", "requires 'async |name| { ... }'"),
        ):
            with self.subTest(body=body):
                self.assertIn(message, self.reject("module proof; async fn main() { " + body + " }", "E_SYNTAX"))

    def test_coalesce_repl_and_formatter_preserve_question_tokens(self):
        self.write('''module sample;
fn n(input: i32 ? ?) -> i32 { (input??Some(4))??5 }
fn wrapped() -> Result<Result<i32>> { Ok(Ok(9)) }
fn both() -> Result<i32> { Ok(wrapped()? ? + 1) }
''')
        formatted = invoke("fmt", self.source)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn("input: i32??", formatted.stdout)
        self.assertIn("(input ?? Some(4)) ?? 5", formatted.stdout)
        self.assertIn("wrapped()? ?", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", self.source).stdout, formatted.stdout)
        for args in [(), ("--engine", "native")] if sys.platform in ("darwin", "linux") else [()]:
            with self.subTest(args=args):
                run = self.repl("n(None)\nn(Some(None))\nn(Some(Some(8)))\n:quit\n", *args, self.source)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "4\n5\n8\n", ""))

    def test_optional_chain_formatter_navigation_and_repl(self):
        self.write('''module demo;
struct Item { n: i32; }
fn get(value: Item?) -> i32? { value ?. n }
fn number(value: Item?) -> i32 { (value?.n) ?? 3 }
''')
        formatted = invoke("fmt", self.source)
        self.assertEqual(formatted.returncode, 0, formatted.stderr)
        self.assertIn("value?.n", formatted.stdout)
        self.assertIn("(value?.n) ?? 3", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", self.source).stdout, formatted.stdout)
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        data = json.loads(inspected.stdout)
        member = next(i for i, sym in enumerate(data["symbols"]) if sym["name"] == "n")
        self.assertEqual(sum(x.get("symbol") == member and not x.get("declaration", False)
                             for x in data["occurrences"]), 2)
        for args in [(), ("--engine", "native")] if sys.platform in ("darwin", "linux") else [()]:
            with self.subTest(args=args):
                run = self.repl("number(None)\nnumber(Some(Item { n: 8 }))\n:quit\n", *args, self.source)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "3\n8\n", ""))

    def test_string_clone_and_into_navigation_and_repl(self):
        source = '''module demo;
fn independent(value: String) -> String { value.clone() }
fn make() -> String { "demo".into() }
'''
        self.write(source)
        inspected = invoke("inspect", self.source)
        self.assertEqual(inspected.returncode, 0, inspected.stderr)
        entries = json.loads(inspected.stdout)["occurrences"]
        for member in ("clone", "into"):
            item = next(entry for entry in entries if entry.get("detail") == member + " -> String")
            self.assertNotIn("definition", item)
            span = item["range"]
            line = source.splitlines()[span["start"]["line"]]
            self.assertEqual(line[span["start"]["character"]:span["end"]["character"]], member)
        for args in [(), ("--engine", "native")] if sys.platform in ("darwin", "linux") else [()]:
            with self.subTest(args=args):
                run = self.repl('make()\ntext::byte_len(make())\ntext::byte_len(independent("prompt".into()))\n:quit\n',
                                *args, self.source)
                self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "<masked>\n4\n6\n", ""))

    def test_patient_id_shared_arguments_and_forwarding_lower_across_modules(self):
        self.modules({"lookup.sal": '''module lookup;
export fn read(id: &PatientId, number: i32) -> i32 { number }
'''})
        self.write('''module demo;
import lookup;
struct Packet { id: PatientId; }
fn forward(id: &PatientId) -> i32 {
    fn inner(value: &PatientId) -> i32 { lookup::read(number: 4, id: value) }
    inner(id)
}
fn owned(id: PatientId) -> i32 {
    let value = forward(&id);
    value + lookup::read(&id, 5)
}
fn field(packet: &Packet) -> i32 { forward(&packet.id) }
fn main() { io::println("ready"); }
''')
        checked = invoke("check", self.source)
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (0, "", ""))
        compiled = invoke("emit-llvm", self.source)
        self.assertEqual(compiled.returncode, 0, compiled.stderr)
        self.assertRegex(compiled.stdout, r"call i32 @salus\.fn\.\d+\(i32 %t\d+, ptr %t\d+, i32 %t\d+\)")
        self.assertIn("getelementptr inbounds", compiled.stdout)
        self.assert_engines((0, "ready\n", ""))

    def test_nominal_result_layout_limits_name_the_first_linked_type_use(self):
        self.write("module sample;\nimport layout;\nfn main() {}\n")
        library = self.source.with_name("layout.sal")
        declarations = ["module layout;", "struct Nest0 { child: i32; }"]
        declarations += [f"struct Nest{i} {{ child: Nest{i - 1}; }}" for i in range(1, 256)]
        for clause, rejected in (
            ("fn identity(value: Result<Nest253>) -> Result<Nest253> { value }", False),
            ("fn identity(value: Result<Nest254>) -> Result<Nest254> { value }", True),
            ("fn identity(value: Result<Nest255>) -> Result<Nest255> { value }", True),
            ("struct TooDeep { child: Result<Nest255>; }", True),
        ):
            with self.subTest(clause=clause):
                library.write_text("\n".join([*declarations, clause]) + "\n", encoding="utf-8")
                checked = invoke("check", self.source)
                self.assertEqual((checked.returncode, checked.stdout), (int(rejected), ""), checked)
                if rejected:
                    self.assertIn(f"{library}:{len(declarations) + 1}:{clause.index('Result<') + 1}: [E_TYPE]", checked.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_nominal_result_reload_keeps_live_values_and_rejects_a_new_payload_type(self):
        source = '''module proof;
struct Volume { id: i32; }
struct Other { id: i32; }
fn load() -> Result<Volume> { Result::Ok(Volume { id: 7 }) }
fn gate() { let marker = 0; }
fn take(value: Result<Volume>) -> i32 {
    match value { Result::Ok(volume) => volume.id, Result::Err(_) => 0 }
}
fn read() -> i32 { let saved = load(); gate(); take(saved) }
fn main() { io::println(read()); io::println(read()); }
'''
        incompatible = source.replace("Result<Volume>", "Result<Other>").replace("Volume { id: 7 }", "Other { id: 7 }")
        changed = source.replace("id: 7", "id: 9")
        self.write(source)
        prompt_result = self.repl("let stored: Result<Volume> = load();\ntake(stored)\n", self.source)
        self.assertEqual((prompt_result.returncode, prompt_result.stdout, prompt_result.stderr),
                         (0, "stored : Result<Volume>\n7\n", ""))
        with self.live_debugger() as (child, prompt):
            prompt("b 5")
            self.assertIn("[breakpoint]", prompt("c"))
            self.write(incompatible)
            self.assertIn("type layout changed", prompt("reload"))
            self.write(changed)
            self.assertIn("updated function bodies", prompt("reload"))
            self.assertIn("[breakpoint]", prompt("c"))
            out, err = child.communicate(b"c\n", timeout=12)
        self.assertEqual((child.returncode, out), (0, b"7\n9\n"), err)
        if sys.platform in ("darwin", "linux"):
            self.write(source)
            with self.live_native_repl(self.source) as (child, console, _, _):
                console(":type load()\n", "Result<Volume>")
                self.native_pause(child, ":break gate\nread()\n", "proof::gate", 2)
                self.write(incompatible)
                refused = self.native_repl_diagnostic(child, ":reload\n", b"previous native module kept")
                self.assertIn(b"interface", refused)
                self.write(changed)
                self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
                self.native_repl_diagnostic(child, ":clear\n", b"Native breakpoint cleared.")
                console(":continue\n", "7")
                console("read()\n", "9")
                out, err = child.communicate(timeout=12)
            self.assertEqual((child.returncode, out, err), (0, b"", b""))

    def test_native_repl_diagnostic_waits_for_a_complete_line(self):
        from io import BytesIO
        from unittest.mock import Mock, patch

        for marker, fragments in (
                (b"[E_TYPE]", (b"cell:1:1: [E_TYPE]", b" static check failed", b"\n")),
                (b"Native module reloaded.", (b"Native module reloaded.", b"\n")),
                (b"Paused before native call: proof::gate (depth 2).\n",
                 (b"Paused before native call: proof::gate", b" (depth 2).\n")),
                (b"Native breakpoints:\n  first::value\n",
                 (b"Native breakpoints:\n", b"  first::value\n"))):
            with self.subTest(marker=marker):
                child = Mock()
                child.stdin = BytesIO()
                with patch("select.select", return_value=([child.stderr], [], [])), \
                        patch("os.read", side_effect=fragments) as read:
                    diagnostic = self.native_repl_diagnostic(child, "command\n", marker)
                self.assertEqual(diagnostic, b"".join(fragments))
                self.assertEqual(read.call_count, len(fragments))
                self.assertEqual(child.stdin.getvalue(), b"command\n")

    def test_repl_side_effects_input_and_traces_are_per_session(self):
        data = self.source.with_suffix(".txt")
        data.write_text("first\nsecond\n", encoding="utf-8")
        self.write("""module helpers;
fn side(c: AtomicI32) -> i32 { c.store(c.load() + 1); c.load() }
async fn child() { log::info("PRIVATE-SENTINEL"); trace::audit("PRIVATE-SENTINEL"); }
fn impure() -> bool { io::println("PRIVATE-SENTINEL"); true }
""")
        cells = (":type io::read_line()\nlet line = io::read_line()\nline\n"
                 'text::field(line, "\\n", 0) == "first"\n'
                 'text::field(io::read_line(), "\\n", 0) == "second"\n'
                 "let c = AtomicI32::new(0)\n:type side(c)\nside(c)\nc.load()\n"
                 ":trace on\ntime::sleep_until(7).await\ntime::now()\n:trace off\n"
                 "task::scope(async |s| { s.spawn(child()); }).await\n"
                 'Phi::new("PRIVATE-SENTINEL")\nio::println("PRIVATE-SENTINEL")\n'
                 'assert(impure())\nc.load()\n')
        result = self.repl(cells, "--input", data, self.source)
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout.splitlines(), ["str", "line : str", "<masked>", "true", "true",
                         "c : AtomicI32", "i32", "1", "1", "7", "<masked>", "<masked>", "<masked>", "1"])
        self.assertIn("clock tick=7", result.stderr)
        self.assertIn("E_TYPE", result.stderr)
        self.assertIn("<masked>", result.stderr)
        self.assertNotIn("PRIVATE-SENTINEL", result.stdout + result.stderr)

    def test_repl_load_is_transactional_and_reset_keeps_the_loaded_module(self):
        lib = self.source.with_name("작업 $lib name.sal")
        lib.write_text("module example; fn twice(n: f64) -> f64 { n + n }", encoding="utf-8")
        self.write("module bad; fn broken() { missing; }")
        result = self.repl("let old = 4\n:load " + str(self.source) + "\nold\n:load " + str(lib) +
                           "\nold\nlet answer = twice(3)\nanswer\n:reset\nanswer\ntwice(5)\n"
                           ":{\nio::println(987654321)\n")
        self.assertEqual(result.returncode, 0, result)
        self.assertIn("E_NAME", result.stderr)
        for line in ("4", "6", "10"):
            self.assertIn(line, result.stdout.splitlines())
        self.assertNotIn("987654321", result.stdout + result.stderr)
        self.assertEqual(self.repl("", self.source).returncode, 1)
        self.assertEqual(self.repl("", "--input", lib.parent / "missing").returncode, 2)
        for args in (("--input",), ("--bogus",), (lib, lib), ("--input", lib, "--input", lib)):
            self.assertEqual(self.repl("", *args).returncode, 2)

    def test_repl_channel_and_input_cursor_survive_cells(self):
        self.write("module lib; fn bytes(s: str) -> i32 { text::byte_len(s) }")
        data = self.source.with_suffix(".txt")
        data.write_bytes(b"a\nbb\nccc\n")
        result = self.repl("let q = channel::bounded(1)\nq.send(19).await\nq.recv().await\n"
                           "bytes(io::read_line())\n:reset\nbytes(io::read_line())\n"
                           f":load {self.source}\nbytes(io::read_line())\n", self.source, "--input", data)
        self.assertEqual((result.returncode, result.stderr), (0, ""), result)
        self.assertEqual(result.stdout.splitlines(), ["q : Channel<i32>", "19", "2", "3", "4"])

    def test_repl_async_panic_and_close_failure_run_cleanup(self):
        self.write("""module cleanup;
struct G { id: i32; ~G() { io::println(self.id); } }
struct Bomb { ~Bomb() { assert(false); } }
async fn explode() { assert(false); }
""")
        result = self.repl("let keep = G { id: 71 }\n"
                           "task::scope(async |s| { s.spawn(explode()); }).await\n"
                           ":own keep\n{ return; }\nlet last = Bomb {}\n:quit\n", self.source)
        self.assertEqual(result.returncode, 1, result)
        self.assertEqual(result.stdout.splitlines(), ["keep : G", "71", "last : Bomb"])
        self.assertEqual(result.stderr.count("E_RUNTIME"), 2)
        self.assertIn("E_NAME", result.stderr)
        self.assertIn("E_TYPE", result.stderr)

    def test_repl_multiline_cells_do_not_dispatch_commands_or_echo_literals(self):
        result = self.repl(":{\r\n:quit\r\n:}\r\n"
                           ':{\n{ let text = "PRIVATE-SENTINEL"; text }\n:}\n'
                           ':type "\nPRIVATE-SENTINEL\n:own PRIVATE-SENTINEL\n42\n')
        self.assertEqual(result.returncode, 0, result)
        self.assertEqual(result.stdout.splitlines(), ["<masked>", "42"])
        self.assertIn("E_SYNTAX", result.stderr)
        self.assertNotIn("PRIVATE-SENTINEL", result.stderr)

    def test_atomic_receiver_and_argument_are_evaluated_once_in_order(self):
        self.effects('''module once;
fn receiver(c: AtomicI32) -> AtomicI32 { trace::audit("cell"); c }
fn argument() -> i32 { trace::audit("value"); 12 }
struct OnExit { cell: AtomicI32; ~OnExit() { self.cell.store(17); } }
fn main() {
    let c = AtomicI32::new(1);
    receiver(c).store(argument());
    { let g = OnExit { cell: c }; io::println(c.load()); }
    io::println(c.load());
}''', ["audit:cell", "audit:value", "stdout:12", "stdout:17"])

    def test_fixed_atomic_schedules_choose_runnable_tasks_instead_of_inspecting_function_names(self):
        source = (ROOT / "examples/atomic.sal").read_text(encoding="utf-8")
        first, second = "s.spawn(write(cell));", "s.spawn(read(cell, result));"
        self.assertEqual((source.count(first), source.count(second)), (1, 1))
        self.write(source.replace(first, "SWAP").replace(second, first).replace("SWAP", second))
        for schedule, value in (("store-first", 0), ("load-first", 1)):
            run = invoke("run", "--trace-result", "--schedule", schedule, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "", f"result i32:{value}\n"))

    def test_i32_entry_return_is_separate_from_exit_status_and_effects(self):
        for ret in ("-2147483648", "1", "2147483647"):
            self.write("module result; fn main() -> i32 { io::println(\"body\"); return " + ret + "; }")
            plain = invoke("run", self.source)
            self.assertEqual((plain.returncode, plain.stdout, plain.stderr), (0, "body\n", ""))
            traced = invoke("run", "--trace-result", self.source)
            self.assertEqual((traced.returncode, traced.stdout, traced.stderr), (0, "body\n", f"result i32:{ret}\n"))
        self.write("module unit; fn main() {}")
        self.assertEqual(invoke("run", "--trace-result", self.source).stderr, "result unit\n")
        self.write("module result; async fn main() -> i32 { io::println(\"before\"); assert(false); 5 }")
        failed = invoke("run", "--trace-result", self.source)
        self.assertEqual((failed.returncode, failed.stdout), (1, "before\n"))
        self.assertIn("[E_RUNTIME]", failed.stderr)
        self.assertNotIn("result i32:", failed.stderr)
        self.reject("module result; fn main() -> bool { true }", "E_TYPE")

    def test_completed_scope_disarms_its_deadline_and_expired_scope_skips_the_body(self):
        self.write('''module disarm;
fn once(x: i32) -> i32 { trace::audit("deadline"); x }
async fn main() {
    let s: i32 = 7;
    let ok = task::timeout_at(once(s), async |s| { time::sleep_until(2).await; }).await;
    io::println(ok);
    let expired = task::timeout_at(once(1), async |s| { io::println("late"); }).await;
    io::println(expired);
    time::sleep_until(9).await;
}''')
        run = invoke("run", "--schedule", "deadline-first", "--trace-tasks", self.source)
        self.assertEqual((run.returncode, run.stdout), (0, "true\nfalse\n"), run.stderr)
        lines = run.stderr.splitlines()
        self.assertEqual(lines.count("audit:deadline"), 2)
        self.assertEqual([s for s in lines if s.startswith("clock ")], ["clock tick=2", "clock tick=9"])

    def test_outer_timeout_waits_for_nested_descendants_and_spares_peer(self):
        self.write(GUARDS + '''
async fn leaf() { let g = make("leaf"); time::sleep_until(7).await; io::println("late leaf"); }
async fn tree() {
    let g = make("tree");
    let inner = task::timeout_at(5, async |s| {
        task::scope(async |branch| { branch.spawn(leaf()); time::sleep_until(8).await; }).await;
    }).await;
    io::println(inner);
}
async fn peer() { time::sleep_until(4).await; io::println("peer"); }
async fn main() {
    task::scope(async |all| {
        all.spawn(peer());
        let done = task::timeout_at(3, async |s| { s.spawn(tree()); }).await;
        io::println(done);
        time::sleep_until(7).await;
    }).await;
}''')
        for order in ("receiver-first", "sender-first", "deadline-first"):
            run = subprocess.run([str(BINARY), "run", "--schedule", order, "--trace-tasks", str(self.source)],
                                 text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=5)
            self.assertEqual(run.returncode, 0, run.stdout)
            lines = run.stdout.splitlines()
            effects = [s for s in lines if not s.startswith(("clock ", "task="))]
            self.assertCountEqual(effects[:2], ["audit:tree", "audit:leaf"])
            self.assertEqual(effects[2:], ["false", "peer"])
            self.assertEqual([s for s in lines if s.startswith("clock ")],
                             ["clock tick=3", "clock tick=4", "clock tick=7"])


if __name__ == "__main__":
    run_cli_unittest(globals())
