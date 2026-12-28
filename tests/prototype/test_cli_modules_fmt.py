"""Salus prototype CLI regression suite (test_cli_modules_fmt)."""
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


class PrototypeCLIModulesFmt(PrototypeCLIBase):

    def test_constexpr_rejects_effects_and_bounds_evaluation_without_changing_runtime_errors(self):
        negatives = (
            ("constexpr fn f(n: i32) -> i32 { n + 1 }\nconst X: i32 = f(2147483647);", "overflow", 2),
            ("constexpr fn f(n: f64) -> f64 { 2.0 / n }\nconst X: f64 = f(0.0);", "division by zero", 2),
            ("fn plain() -> i32 { 1 }\nconst X: i32 = plain();", "only call a constexpr fn", 3),
            ('constexpr fn f() -> i32 { if false { io::println("never"); } 1 }', "visible constexpr fn", 2),
            ("constexpr fn f() -> i32 { time::now() }", "visible constexpr fn", 2),
            ("constexpr fn f(n: i32 = 0) -> i32 { n }", "contracts or default arguments", 2),
            ("constexpr fn f(n: i32) -> i32 pre(n >= 0) { n }", "contracts or default arguments", 2),
            ("constexpr fn f() -> [i32; 2] { [1, 2] }", "requires a scalar result", 2),
            ("enum Status { Idle }\nconstexpr fn f() -> i32 { let x = Status::Idle; 1 }", "requires a scalar value", 3),
            ("constexpr fn f(n: i32) -> i32 { if n > 0 { f(n - 1) } else { n } }", "cyclic constexpr", 2),
            ("constexpr fn a() -> i32 { b() }\nconstexpr fn b() -> i32 { a() }", "cyclic constexpr", 3),
            ("const K: i32 = get();\nconstexpr fn get() -> i32 { K }", "cyclic initializer", 3),
        )
        for code, reason, line in negatives:
            with self.subTest(code=code):
                stderr = self.reject("module experiment;\n" + code + "\nfn main() {}\n", "E_TYPE", line)
                self.assertIn(reason, stderr)
        for reverse in (False, True):
            chain = ["constexpr fn f0(x: i32) -> i32 { x }", *(
                f"constexpr fn f{i}(x: i32) -> i32 {{ f{i - 1}(x) }}" for i in range(1, 65))]
            with self.subTest(reverse=reverse):
                below = "\n".join(reversed(chain[:-1]) if reverse else chain[:-1])
                decls = "\n".join(reversed(chain) if reverse else chain)
                self.valid(f"module experiment;\nconst K: i32 = f63(7);\n{below}\n"
                           "fn main() { io::println(K); }", "7\n")
                stderr = self.reject("module experiment;\n" + decls + "\nfn main() {}\n", "E_TYPE")
                self.assertIn("constexpr call depth exceeds 64", stderr)
        branching = "\n".join(["constexpr fn f0() -> i32 { 1 }", *(
            f"constexpr fn f{i}() -> i32 {{ f{i - 1}() + f{i - 1}() }}" for i in range(1, 17))])
        stderr = self.reject(f"module experiment;\nconst K: i32 = f16();\n{branching}\nfn main() {{}}",
                             "E_TYPE")
        self.assertIn("constexpr evaluation exceeds 100000 expressions", stderr)

        self.write("""module experiment;
constexpr fn quotient(d: i32) -> i32 { 10 / d }
constexpr fn choose(ok: bool) -> i32 {
    if ok || quotient(0) == 0 { return 4; }
    5
}
const K: i32 = choose(true);
fn main() { io::println(K); io::println(quotient(0)); }
""")
        checked = invoke("check", self.source)
        self.assertEqual((checked.returncode, checked.stderr), (0, ""))
        self.assert_engines((1, "4\n", f"{self.source}:2:43: [E_RUNTIME] i32 division by zero\n"))

    def test_dotted_single_import_preserves_module_errors_and_reports_ambiguity(self):
        root = self.modules({
            "lib/api.sal": "module lib.api; export struct Ticket; struct Secret;\n",
            "lib/origin.sal": "module lib.origin; export fn exported() {} export fn alternate() {} fn hidden() {} "
                              "export struct Dual; export fn Dual() {}\n",
            "lib/glob.sal": "module lib.glob; export fn Ticket() {}\n",
            "lib/cycle.sal": "module lib.cycle; import lib.api; export fn member() {}\n",
        })
        for imported, code, message in (
            ("lib.api.Secret", "E_MODULE_PRIVATE", "private to module"),
            ("lib.api.Missing", "E_NAME", "has no member"),
            ("lib.api.Ticket as assert", "E_NAME", "conflicts with a built-in name"),
        ):
            with self.subTest(imported=imported):
                self.assertIn(message, self.reject(f"module experiment;\nimport {imported};\nfn main() {{}}", code, 2))

        actual = root / "lib/api/Ticket.sal"
        actual.parent.mkdir()
        self.write("module experiment;\nimport lib.api.Ticket;\nfn main() {}\n")
        for text, code, target in (
            ("module lib.api.Ticket; export struct Exact;\n", "E_NAME", self.source),
            ("module lib.api.Ticket; fn broken( {}\n", "E_SYNTAX", actual),
            ("module lib.api.Other; export struct Exact;\n", "E_MODULE_NAME", actual),
        ):
            with self.subTest(code=code):
                actual.write_text(text, encoding="utf-8")
                rejected = invoke("check", self.source)
                self.assertEqual(rejected.returncode, 1, rejected.stderr)
                self.assertIn(f"{target}:", rejected.stderr)
                self.assertIn(f"[{code}]", rejected.stderr)
                if target == self.source:
                    self.assertIn(":2:16: [E_NAME]", rejected.stderr)
                    self.assertIn("both a member and a submodule named `Ticket`", rejected.stderr)
        actual.unlink()
        actual.mkdir()
        unreadable = invoke("check", self.source)
        self.assertEqual(unreadable.returncode, 1, unreadable.stderr)
        self.assertIn("[E_MODULE_NOT_FOUND] cannot read module `lib.api.Ticket`", unreadable.stderr)
        actual.rmdir()
        actual.write_text("module lib.api.Ticket; export struct Exact;\n", encoding="utf-8")
        parent = root / "lib/api.sal"
        for member, code in (("exported", 1), ("hidden", 0), ("Dual", 0)):
            parent.write_text(f"module lib.api; export import lib.origin.{{{member} as Ticket}};\n", encoding="utf-8")
            selected = invoke("check", self.source)
            self.assertEqual(selected.returncode, code, selected.stderr)
            if code:
                self.assertIn("both a member and a submodule", selected.stderr)

        for declarations, expected in (
            ("export import lib.origin.{exported as Ticket, alternate as Ticket};", "[E_NAME] re-export `Ticket`"),
            ("export import lib.origin.{exported as Ticket}; struct Ticket;", "[E_NAME] re-export `Ticket`"),
            ("import lib.origin.{alternate as Ticket}; export import lib.origin.{exported as Ticket};", "[E_NAME] re-export `Ticket`"),
            ("import lib.origin.alternate as Ticket; export import lib.origin.{exported as Ticket};", "[E_NAME] re-export `Ticket`"),
            ("export import lib.origin.{exported as Ticket}; import lib.origin.alternate as Ticket;", "[E_NAME] selected import `Ticket`"),
            ("import lib.glob.*; export import lib.origin.{exported as Ticket};", "[E_NAME] re-export `Ticket`"),
            ("import lib.cycle; export import lib.origin.{exported as Ticket};", "[E_MODULE_CYCLE]"),
            ("import lib.api.Ticket as Child; export struct Ticket;", "both a member and a submodule named `Ticket`"),
            ("import lib.api.Ticket as Child; export import lib.origin.{exported as Ticket};", "both a member and a submodule named `Ticket`"),
        ):
            with self.subTest(declarations=declarations):
                parent.write_text(f"module lib.api; {declarations}\n", encoding="utf-8")
                self.write("module experiment;\nimport lib.api.Ticket;\nfn main() { let _ = Ticket::Exact {}; }\n")
                exact = invoke("check", self.source)
                self.assertEqual((exact.returncode, exact.stdout, exact.stderr), (0, "", ""))
                self.write("module experiment;\nimport lib.api.{Ticket};\nfn main() {}\n")
                ambiguous_binding = invoke("check", self.source)
                self.assertEqual(ambiguous_binding.returncode, 1, ambiguous_binding)
                self.assertIn(expected, ambiguous_binding.stderr)

    @unittest.skipUnless(os.name == "posix", "interactive CLI")
    def test_dotted_single_import_replay_uses_only_recorded_modules(self):
        body = "module lib.api;\nexport fn value() -> i32 {\n    let n: i32 = 7;\n    n\n}\n"
        root = self.modules({"lib/api.sal": body})
        self.write("module experiment;\nimport lib.api.value;\nfn main() { io::println(value()); io::println(value()); }\n")
        record, store = root / "witness.salrec", root / "recorded-sources"
        state = self.key_state()
        with self.live_debugger("--record", record, "--keep-sources", store, state=state) as (child, prompt):
            prompt("b 1:3")
            self.assertIn("[breakpoint] lib.api::value", prompt("c"))
            (root / "lib/api.sal").write_text(body.replace("= 7", "= 8"), encoding="utf-8")
            self.assertIn("(revision 2)", prompt("reload"))
            prompt("d 1:3")
            out, diagnostics = child.communicate(b"c\n", timeout=10)
        self.assertEqual((child.returncode, out), (0, b"7\n8\n"), diagnostics)
        (root / "lib/api.sal").unlink()
        self.modules({"lib/api/value.sal": "module lib.api.value; export fn marker() {}\n"})
        result = self.recorded("replay", record, "--sources-from", store, state=state)
        self.assertEqual((result.returncode, result.stdout), (0, b"7\n8\n"), result.stderr)

    def test_private_selected_imports_reject_ambiguity_and_do_not_reexport(self):
        self.modules({
            "lib/source.sal": ("module lib.source; export fn value() {} fn hidden() {}\n"
                               "struct Secret; export fn expose() -> Secret { Secret {} }\n"),
            "lib/other.sal": "module lib.other; export fn value() {}\n",
            "lib/bridge.sal": "module lib.bridge; import lib.source.{value as selected}; export fn call() { selected(); }\n",
        })
        self.modules({"lib/errors.sal": "module lib.errors; export enum Error { Failure }\n"})
        selected_error = '''module experiment; import lib.errors.{Error};
fn selected() -> Result<void, Error> { Result::Err(Error::Failure) }
fn builtin() -> Result<void> { let _ = u8::try_from(256)?; }
'''
        self.write(selected_error + '''fn main() {
    match selected() { Result::Ok => {}, Result::Err(Error::Failure) => io::println(1) };
    match builtin() { Result::Ok => {}, Result::Err(_) => io::println(2) };
}
''')
        self.assert_engines((0, "1\n2\n", ""))
        for signature, call in (("Result<void>", "selected()"), ("Result<void, Error>", "builtin()")):
            with self.subTest(signature=signature):
                error = self.reject(selected_error + f"fn incompatible() -> {signature} {{ {call}?; }}\nfn main() {{}}\n",
                                    "E_TYPE", 4)
                self.assertIn("`?` error type", error)
                self.assertIn("lib.errors::Error", error)
        for header, body, code, reason in (
            ("import lib.source.{hidden};", "", "E_MODULE_PRIVATE", "private to module"),
            ("import lib.source.{missing};", "", "E_NAME", "has no member `missing`"),
            ("import lib.source.{value as main};", "", "E_NAME", "conflicts"),
            ("import lib.source.*; import lib.other.*;", "", "E_NAME", "conflicts"),
            ("import lib.source.{value as s}; import lib.other as s;", "", "E_MODULE_QUALIFIER", "selected import"),
            ("import lib.other as s; import lib.source.{value as s};", "", "E_NAME", "conflicts"),
            ("import lib.bridge;", "bridge::selected();", "E_NAME", "selected"),
            ("import lib.bridge.*;", "selected();", "E_NAME", "selected"),
            ("import lib.source.*;", "hidden();", "E_NAME", "hidden"),
            ("import lib.source.*;", "source::value();", "E_NAME", "not a built-in namespace"),
            ("import lib.source.{expose};", "let x = expose();", "E_MODULE_PRIVATE", "private to its module"),
            ("import med.units.*;", "", "E_MODULE_UNSUPPORTED", "local modules"),
            ("import lib.source {value};", "", "E_SYNTAX", "after the import"),
            ("import lib.source*;", "", "E_SYNTAX", "after the import"),
            ("import lib.source.{value as i32};", "", "E_NAME", "built-in name"),
            ("import lib.source.*; import lib.source.{value};", "", "E_NAME", "conflicts"),
        ):
            with self.subTest(header=header, body=body):
                self.entry(header, body)
                result = invoke("run", self.source)
                self.assertEqual((result.returncode, result.stdout), (1, ""), result.stderr)
                self.assertIn(f"[{code}]", result.stderr)
                self.assertIn(reason, result.stderr)

    def test_project_checks_resolve_from_the_entry_directory_and_link_a_diamond_once(self):
        root = self.modules({
            "lib/base.sal": "module lib.base;\nexport fn one() -> i32 { 1 }\n",
            "lib/left.sal": "module lib.left;\nimport lib.base;\nexport fn value() -> i32 { base::one() + 10 }\n",
            "lib/right.sal": "module lib.right;\nimport lib.base;\nexport fn value() -> i32 { base::one() + 20 }\n",
            "checks/extra.sal": "module extra;\nimport lib.left;\n#[test]\nfn left_value() { assert(left::value() == 11); }\n",
        })
        self.write("module experiment;\nimport lib.left;\nimport lib.right;\n"
                   "fn main() { io::println(left::value() + right::value()); }\n")
        ir = invoke("emit-llvm", self.source)
        self.assertEqual(ir.returncode, 0, ir)
        # main, left::value, right::value, base::one이다. base를 두 번 읽으면 함수가 하나 더 생긴다.
        self.assertEqual(len(re.findall(r"^define internal \S+ @salus\.fn\.\d+\(", ir.stdout, re.M)), 4)
        self.assertEqual(invoke("run", self.source).stdout, "32\n")
        proj = root / "modules.salproj"
        proj.write_text('entry "case.sal";\nchecks "checks";\n', encoding="utf-8")
        report = self.suite("--engines=both", target=proj)
        self.assertEqual([(c["name"], c["status"]) for c in report["cases"]], [("left_value", "passed")])
        self.assertEqual(invoke("verify", proj).returncode, 0)
        # 같은 파일을 직접 주면 그 파일의 디렉터리가 모듈 뿌리다. 프로젝트 밖의 실행은 명시적으로 실패한다.
        direct = self.suite(target=root / "checks/extra.sal", status=1)
        self.assertEqual([(e["line"], e["column"], e["code"]) for e in direct["errors"]], [(2, 8, "E_MODULE_NOT_FOUND")])

    def test_project_option_runs_only_the_selected_check_with_the_entry_module_root(self):
        top = self.source.parent / "작업 dir"
        files = {
            "src/app.sal": "module app;\nimport mods.b;\nfn main() { io::println(b::two()); }\n",
            "src/mods/b.sal": "module mods.b;\nexport fn two() -> i32 { 2 }\n#[test]\nfn valid() { assert(false); }\n",
            "src/mods/a.sal": "module mods.a;\nimport mods.b;\n#[test]\nfn valid() { assert(b::two() == 2); }\n"
                              "#[test]\nfn broken() { assert(false); }\n",
            "elsewhere/c.sal": "module c;\n#[test]\nfn valid() { }\n",
            "p.salproj": 'entry "src/app.sal";\nchecks "src/mods";\n',
            "q.salproj": 'entry "elsewhere/c.sal";\nchecks "elsewhere";\n',
        }
        for name, text in files.items():
            (top / name).parent.mkdir(parents=True, exist_ok=True)
            (top / name).write_text(text, encoding="utf-8")
        chosen, proj = top / "src/mods/a.sal", top / "p.salproj"
        # 프로젝트 없이 고르면 a.sal의 디렉터리가 뿌리라서 mods/mods/b.sal을 찾는다.
        alone = self.suite("--filter", "valid", target=chosen, status=1)
        self.assertEqual([e["code"] for e in alone["errors"]], ["E_MODULE_NOT_FOUND"])
        for engines in ("ast", "mir", "native", "both"):
            report = self.suite("--engines=" + engines, "--project", proj, "--filter", "valid", target=chosen)
            self.assertEqual([(c["file"], c["name"], c["status"]) for c in report["cases"]],
                             [(str(chosen), "valid", "passed")], engines)
            self.assertEqual(report["errors"], [])
        # 필터가 없으면 고른 파일의 테스트만 돈다. b.sal의 같은 이름 실패 테스트는 섞이지 않는다.
        whole = self.suite("--project", proj, target=chosen, status=1)
        self.assertEqual([(c["name"], c["status"]) for c in whole["cases"]], [("valid", "passed"), ("broken", "failed")])
        # 디렉터리를 주면 그 디렉터리 안의 checks 소스만 실행하며 뿌리는 여전히 entry의 디렉터리다.
        folder = self.suite("--project", proj, "--filter", "valid", target=top / "src/mods", status=1)
        self.assertEqual(sorted((Path(c["file"]).name, c["status"]) for c in folder["cases"]),
                         [("a.sal", "passed"), ("b.sal", "failed")])
        # 상대 경로 대상도 같은 소속 규칙을 따른다.
        relative = subprocess.run([str(BINARY), "test", "--json", "--project", "p.salproj", "--filter", "valid",
                                   "src/mods/a.sal"], capture_output=True, text=True, timeout=12, cwd=top)
        self.assertEqual(relative.returncode, 0, relative)
        self.assertEqual(json.loads(relative.stdout)["cases"][0]["status"], "passed")
        listed = self.suite("--list", "--project", proj, target=chosen)
        self.assertEqual([c["name"] for c in listed["cases"]], ["valid", "broken"])
        missing = self.suite("--project", proj, "--filter", "absent", target=chosen, status=1)
        self.assertEqual([e["code"] for e in missing["errors"]], ["E_TEST_NONE"])
        # 모순된 조합은 실행 전에 거부한다.
        for args, text in ((["--project", proj, top / "elsewhere/c.sal"], "neither the project entry"),
                           (["--project", top / "q.salproj", chosen], "neither the project entry"),
                           (["--project", proj, top / "q.salproj"], "cannot be combined"),
                           (["--project", chosen, chosen], "expects a .salproj"),
                           (["--project", proj, "--project", proj, chosen], "invalid test option")):
            refused = invoke("test", "--json", *args)
            self.assertEqual((refused.returncode, refused.stdout), (2, ""), refused)
            self.assertIn(text, refused.stderr)
        broken = invoke("test", "--json", "--project", top / "absent.salproj", chosen)
        self.assertEqual(broken.returncode, 2)
        self.assertEqual([e["code"] for e in json.loads(broken.stdout)["errors"]], ["E_PROJECT_IO"])
        # 매니페스트를 대상으로 주는 기존 방식은 checks 전체를 실행한다.
        self.assertEqual(len(self.suite(target=proj, status=1)["cases"]), 3)

    def test_independent_declarations_coexist_with_an_exported_scalar_function(self):
        root = self.modules({"lib/util.sal": (
            "module lib.util;\nexport struct Pair { a: i32; b: i32; }\nexport enum Mode { On, Off }\n"
            "async fn helper(n: i32) -> i32 { return 10 / n; }\n"
            "export async fn fetch(n: i32) -> i32 { return helper(n).await + 1; }\n"
            "export fn make(n: i32) -> Pair { Pair { a: n, b: n } }\n"
            "export fn sum(n: i32) -> i32 {\n    let p = make(n);\n"
            "    match Mode::On { Mode::On => p.a + p.b, Mode::Off => 0 }\n}\n")})
        library = root / "lib/util.sal"
        self.entry("import std.io;\nimport lib.util;", "io::println(util::sum(21));")
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "OUTPUT-CANARY\n42\n", ""))
        native = self.native(self.source)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, "OUTPUT-CANARY\n42\n", ""))
        # 다른 모듈의 async fn도 await로 부를 수 있고, 그 안의 실패는 모듈의 위치로 보고한다.
        self.write("module experiment;\nimport std.io;\nimport lib.util;\n"
                   "export async fn main() { io::println(util::fetch(ARG).await); }\n".replace("ARG", "5"))
        for engine in ("ast", "mir"):
            self.assertEqual(invoke("run", "--engine", engine, self.source).stdout, "3\n")
        self.assertEqual(self.native(self.source).stdout, "3\n")
        self.write(self.source.read_text(encoding="utf-8").replace("fetch(5)", "fetch(0)"))
        failure = f"{library}:4:44: [E_RUNTIME] i32 division by zero\n"
        for engine in ("ast", "mir"):
            self.assertEqual(invoke("run", "--engine", engine, self.source).stderr, failure)
        self.assertEqual(self.native(self.source).stderr, failure)
        # 함수 본문은 쓰지 않아도 검사한다.
        text = library.read_text(encoding="utf-8")
        library.write_text(text + "async fn unused() -> i32 { return true; }\n", encoding="utf-8")
        unused = invoke("check", self.source)
        self.assertTrue(unused.stderr.startswith(f"{library}:11:35: [E_TYPE] "), unused.stderr)

    def test_stdin_with_a_saved_path_checks_the_buffer_against_modules_on_disk(self):
        root = self.source.parent / "작업 dir"
        (root / "lib").mkdir(parents=True)
        library = root / "lib/util.sal"
        library.write_text("module lib.util;\nexport fn twice(n: i32) -> i32 { n + n }\n", encoding="utf-8")
        entry = root / "app.sal"
        entry.write_text("module app;\nfn main() { let stale = missing; }\n", encoding="utf-8")
        buffer = b"module app;\nimport std.io;\nimport lib.util;\nfn main() { io::println(util::twice(1)); }\n"
        def check(name, data=buffer, cwd=None, *flags):
            return subprocess.run([str(BINARY), "check", *flags, "--stdin", str(name)], input=data,
                                  capture_output=True, text=False, cwd=cwd, timeout=5)
        self.assertEqual(check(entry).returncode, 0, check(entry))
        self.assertEqual(check(Path("작업 dir") / "app.sal", cwd=self.source.parent).returncode, 0)
        wrong = check(entry, buffer.replace(b"twice(1)", b"twice(true)"))
        self.assertTrue(wrong.stderr.decode().startswith(f"{entry}:4:37: [E_TYPE] "), wrong.stderr)
        library.write_text("module lib.util;\nexport fn twice(n: i32) -> i32 { true }\n", encoding="utf-8")
        foreign = check(entry)
        self.assertEqual(foreign.stderr.decode(),
                         f"{library}:2:34: [E_TYPE] return value of `twice` expects i32 but receives bool\n")
        # 디렉터리 없는 이름은 작업 디렉터리를 모듈 뿌리로 쓰지 않는다.
        self.assertIn(b"[E_MODULE_UNSUPPORTED]", check("app.sal", cwd=root).stderr)
        library.write_text("module lib.util;\nexport fn twice(n: i32) -> i32 { n + n }\n", encoding="utf-8")
        # 프로젝트의 checks 소스는 entry의 디렉터리에서 모듈을 찾는다.
        (root / "checks").mkdir()
        extra = root / "checks/extra.sal"
        test = b"module extra;\nimport lib.util;\n#[test]\nfn doubled() { assert(util::twice(2) == 4); }\n"
        proj = root / "app.salproj"
        proj.write_text('entry "app.sal";\nchecks "checks";\n', encoding="utf-8")
        alone = check(extra, test, None, "--library")
        self.assertTrue(alone.stderr.decode().startswith(f"{extra}:2:8: [E_MODULE_NOT_FOUND] "), alone.stderr)
        self.assertEqual(check(extra, test, None, "--library", "--project", str(proj)).returncode, 0)
        extra.write_bytes(test)
        self.assertEqual(invoke("check", "--library", "--project", proj, extra).returncode, 0)
        usage = invoke("check", "--project", root / "app.sal", extra)
        self.assertEqual(usage.returncode, 2)

    def test_schedule_reports_mark_linked_programs_for_command_line_replay(self):
        root = self.modules({"lib/calc.sal": "module lib.calc;\nexport fn divide(n: i32) -> i32 {\n    100 / n\n}\n"})
        library = root / "lib/calc.sal"
        for body, file, line in (("let q = calc::divide(0);", library, 3),
                                 ("let q = calc::divide(1); assert(q == 1);", self.source, 5)):
            with self.subTest(body=body):
                self.entry("import lib.calc;", body)
                explored = invoke("run", "--engine", "mir", "--explore-schedules", "--fingerprint", self.source)
                report = json.loads(explored.stdout)
                self.assertEqual(report["linked"], {"debugger": False, "sources": [str(self.source), str(library)]})
                self.assertEqual((report["failure"]["file"], report["failure"]["line"]), (str(file), line))
                replay = invoke("run", "--engine", "mir", "--schedule-path", report["failure"]["schedulePath"],
                                "--expect-replay", report["fingerprint"], self.source)
                self.assertEqual(replay.returncode, 1)
                self.assertTrue(replay.stderr.startswith(f"{file}:{line}:"), replay.stderr)
                # 탐색기는 여전히 debugger:false를 보고하지만, 일반 디버거는 같은 경로·지문을 고정해 실패한 파일의 줄에서 멈춘다.
                debug = subprocess.run([str(BINARY), "debug", "--schedule-path", report["failure"]["schedulePath"],
                                        "--expect-replay", report["fingerprint"], str(self.source)],
                                       input="panic on\nc\nbt\nc\n", capture_output=True, text=True, timeout=10)
                self.assertEqual((debug.returncode, debug.stdout), (1, "OUTPUT-CANARY\n"), debug)
                self.assertNotIn("[E_MODULE_UNSUPPORTED]", debug.stderr)
                self.assertRegex(debug.stderr, rf"\[panic\] \[E_RUNTIME\] \w+ \S+ at {re.escape(str(file))}:{line}:")
        self.write("module single;\nfn main() { assert(false); }\n")
        single = json.loads(invoke("run", "--explore-schedules", self.source).stdout)
        self.assertNotIn("linked", single)
        self.assertNotIn("file", single["failure"])

    def test_negotiated_schedule_reports_open_linked_paths_in_the_debugger_for_both_engines(self):
        check = "module lib.NAME;\nexport fn check(count: i32) {\n    assert(count == 2);\n}\n"
        root = self.modules({
            "lib/race.sal": "module lib.race;\n\nexport fn increment(cell: AtomicI32) {\n    let previous = cell.load();\n"
                            "    cell.store(previous + 1);\n}\n\nexport async fn update(cell: AtomicI32) { increment(cell); }\n",
            "lib/left.sal": check.replace("NAME", "left"), "lib/right.sal": check.replace("NAME", "right")})
        self.write("module app;\nimport std.io;\nimport lib.race;\nimport lib.left;\nimport lib.right;\n\n"
                   "export async fn main() -> i32 {\n    let gate = text::field(io::read_line(), \"|\", 0);\n"
                   "    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n        s.spawn(race::update(cell));\n"
                   "        s.spawn(race::update(cell));\n    }).await;\n    let count = cell.load();\n"
                   "    if gate == \"LEFT\" { left::check(count); }\n    if gate == \"RIGHT\" { right::check(count); }\n"
                   "    io::println(count);\n    count\n}\n")
        fixture = root / "input ${x}.txt"
        baseline = os.environ.get("SALUS_BASELINE_SCHEDULE_COMPILER")
        def invoke(*args):  # 보고서 바이트를 그대로 비교한다.
            return subprocess.run([str(BINARY), *map(str, args)], capture_output=True, timeout=30)
        for data, code, failed in ((b"", 3, None), (b"LEFT|EXPLORE-CANARY\n", 1, "left"), (b"RIGHT|EXPLORE-CANARY\n", 1, "right")):
            fixture.write_bytes(data)
            reports = []
            for engine in ([], ["--engine", "ast"], ["--engine", "mir"]):
                with self.subTest(data=data, engine=engine):
                    base = ["run", *engine, "--explore-schedules", "--input", fixture]
                    plain = invoke(*base, "--fingerprint", self.source)
                    for order in (["--debug-sources", "1", "--fingerprint"], ["--fingerprint", "--debug-sources", "1"]):
                        negotiated = invoke(*base, *order, self.source)
                        self.assertEqual((negotiated.returncode, negotiated.stderr), (plain.returncode, plain.stderr))
                        self.assertEqual(negotiated.stdout, plain.stdout.replace(b'"linked":{"debugger":false,',
                                                                                b'"linked":{"debugger":true,', 1))
                    self.assertEqual(plain.returncode, code)
                    self.assertNotIn(b"EXPLORE-CANARY", plain.stdout + plain.stderr)
                    if baseline:
                        before = subprocess.run([baseline, *map(str, base), "--fingerprint", str(self.source)],
                                                capture_output=True, timeout=30)
                        self.assertEqual((before.returncode, before.stdout, before.stderr),
                                         (plain.returncode, plain.stdout, plain.stderr))
                    reports.append(json.loads(negotiated.stdout))
            self.assertEqual(reports[0], reports[1])
            self.assertEqual(reports[1], reports[2])
            report = reports[0]
            self.assertEqual(report["linked"]["debugger"], True)
            if failed:
                module = str(root / f"lib/{failed}.sal")
                self.assertEqual((report["failure"]["file"], report["failure"]["line"]), (module, 3))
                path = report["failure"]["schedulePath"]
            else:
                # 상한(종료 코드 3)에 걸린 탐색이 찾은 드문 결과 1도 그 경로로 디버거에서 같은 결과가 된다.
                self.assertTrue(report["runLimit"])
                path = next(o["schedulePath"] for o in report["outcomes"] if o["result"] == 1)
            debug = subprocess.run([str(BINARY), "debug", "--schedule-path", path, "--expect-replay", report["fingerprint"],
                                    "--input", str(fixture), str(self.source)], input="panic on\nc\nbt\nc\n",
                                   capture_output=True, text=True, timeout=10)
            if failed:
                self.assertEqual(debug.returncode, 1, debug)
                self.assertRegex(debug.stderr, rf"\[panic\] \[E_RUNTIME\] \w+ lib\.{failed}::check at {re.escape(module)}:3:")
            else:
                self.assertEqual((debug.returncode, debug.stdout), (0, "1\n"), debug)
            # 입력 한 바이트를 바꾸면 그 지문은 첫 정지·출력 전에 거부한다.
            fixture.write_bytes(data[:-2] + b"X\n" if data else b"\n")
            stale = subprocess.run([str(BINARY), "debug", "--schedule-path", path, "--expect-replay", report["fingerprint"],
                                    "--input", str(fixture), str(self.source)], input="c\n", capture_output=True, text=True,
                                   timeout=10)
            self.assertEqual((stale.returncode, stale.stdout, stale.stderr), (2, "", "salus: replay input has changed\n"))
        # 단일 소스 보고서는 협상해도 바이트가 같다(linked가 없다).
        self.write("module single;\nfn main() { assert(false); }\n")
        for engine in ([], ["--engine", "mir"]):
            plain = invoke("run", *engine, "--explore-schedules", "--fingerprint", self.source)
            negotiated = invoke("run", *engine, "--explore-schedules", "--fingerprint", "--debug-sources", "1", self.source)
            self.assertEqual((negotiated.returncode, negotiated.stdout, negotiated.stderr),
                             (plain.returncode, plain.stdout, plain.stderr))
        # 값·중복·오용은 사용법 오류(종료 코드 2, 빈 출력)이고, AST의 --trace-mir 거부와 replay --info의 별도 문법은 그대로다.
        for args, problem in (
                (["--explore-schedules", "--debug-sources", "1"], "--debug-sources requires --fingerprint"),
                (["--debug-sources", "1"], "--debug-sources requires --explore-schedules"),
                (["--explore-schedules", "--fingerprint", "--debug-sources", "2"],
                 "unsupported --debug-sources protocol (this salus supports 1)"),
                (["--explore-schedules", "--fingerprint", "--debug-sources", "1", "--debug-sources", "1"],
                 "unknown, incomplete or repeated option '--debug-sources'"),
                (["--explore-schedules", "--fingerprint", "--debug-sources"],
                 "unknown, incomplete or repeated option '--debug-sources'"),
                (["--engine", "ast", "--explore-schedules", "--fingerprint", "--debug-sources", "1", "--trace-mir"],
                 "--trace-mir requires a MIR backend")):
            with self.subTest(args=args):
                refused = invoke("run", *args, self.source)
                self.assertEqual((refused.returncode, refused.stdout), (2, b""))
                self.assertTrue(refused.stderr.startswith(f"salus: {problem}\nusage: salus ".encode()), refused.stderr)
        for command in ("debug", "build", "emit-llvm"):
            refused = invoke(command, "--debug-sources", "1", self.source)
            self.assertTrue(refused.stderr.startswith(b"salus: unknown, incomplete or repeated option '--debug-sources'\n"))
        self.assertEqual(invoke("replay", self.source, "--debug-sources", "1").stderr.splitlines()[0],
                         b"salus: --debug-sources requires --info")
        if baseline:
            old = subprocess.run([baseline, "run", "--engine", "mir", "--explore-schedules", "--debug-sources", "1",
                                  "--fingerprint", str(self.source)], capture_output=True, timeout=10)
            self.assertEqual((old.returncode, old.stdout), (2, b""))
            self.assertTrue(old.stderr.startswith(
                b"salus: unknown, incomplete or repeated option '--debug-sources'\nusage: salus "))

    def test_linked_terminal_breakpoints_keep_same_coordinates_in_different_modules_apart(self):
        root, first = self.linked_debug("app.sal", "sources\nb 1:5 if n == 3\nb 3:5 if n == 3\nb 5\nb 2:5 if n == 3\n"
                                        "b 9:5\nb 0:7\nb\nc\nbt\nlocals\nc\nbt\nlocals\nd 3:5\nd 3:5\nb\nc\n")
        app, left, res, right = (str(root / name) for name in ("app.sal", "ward/left.sal", "care/res.sal", "ward/right.sal"))
        self.assertEqual((first.returncode, first.stdout), (0, "body\n"), first)
        transcript = first.stderr.replace("(salus) ", "")
        self.assertTrue(transcript.startswith(f"Salus debugger: {app}, 14 executable lines in 4 linked source files "
                                              "(type 'sources')."), transcript)
        for expected in [
                f"0 {app} (entry)\n1 {left} (module ward.left)\n2 {res} (module care.res)\n3 {right} (module ward.right)\n",
                f"breakpoint at {left}:5 [conditional]\nbreakpoint at {right}:5 [conditional]\nbreakpoint at {app}:5\n",
                # 소멸자의 5행에는 n이 없다. 조건은 그 파일의 그 줄에서 보이는 이름으로만 검사한다.
                "a condition name is outside the scope of this line\n",
                "unknown source ID '9'; type 'sources' to list them\n",
                f"{app}:7 has no executable statement\n",
                f"breakpoints at {app}:5, {left}:5 [conditional], {right}:5 [conditional]\n",
                f"[breakpoint] twice at {app}:5:5 (task 1, frame 4)\n#0 twice at {app}:5:5 (frame 4)\n"
                f"#1 main at {app}:11:5 (frame 1)\n  n: i32 = 1\n",
                # 왼쪽 모듈의 같은 줄(n == 2)은 지나간다. 줄 번호만 비교했다면 여기서 멈췄다.
                f"[breakpoint] ward.right::twice at {right}:5:5 (task 1, frame 6)\n"
                f"#0 ward.right::twice at {right}:5:5 (frame 6)\n#1 main at {app}:11:5 (frame 1)\n  n: i32 = 3\n"
                f"deleted the breakpoint at {right}:5\nno breakpoint at {right}:5\n"
                f"breakpoints at {app}:5, {left}:5 [conditional]\n"]:
            self.assertIn(expected, transcript)
        self.assertEqual(transcript.count("[breakpoint]"), 2)
        self.assertNotIn("ward.left::twice at", transcript)
        # 적중 횟수도 파일마다 따로 센다. 같은 줄 번호를 공유하면 오른쪽 규칙은 두 번째 방문이 되어 멈추지 않는다.
        _, counted = self.linked_debug("app.sal", "b 1:5 hit 1\nb 3:5 hit 1\nc\nc\nc\n")
        self.assertEqual(counted.returncode, 0, counted)
        self.assertEqual(re.findall(r"\[breakpoint\] (\S+) at (\S+?):(\d+):", counted.stderr),
                         [("ward.left::twice", left, "5"), ("ward.right::twice", right, "5")])
        # 조건의 실행 오류는 규칙이 걸린 파일의 위치로 한 번 알리고 그 방문을 건너뛴다.
        _, faulted = self.linked_debug("app.sal", "b 1:5 if 8 / (n - 2) == 1\nb 3:5 if 8 / (n - 2) == 8\nc\nc\n")
        self.assertEqual(faulted.returncode, 0, faulted)
        self.assertIn(f"condition error at {left}:5; skipped this visit\n", faulted.stderr)
        self.assertEqual(re.findall(r"\[breakpoint\] (\S+) at (\S+?):", faulted.stderr), [("ward.right::twice", right)])
        # 시작 소스만 쓰는 b LINE은 이전 의미 그대로다. 디버거 없는 MIR 실행과 같은 출력이다.
        _, entry = self.linked_debug("app.sal", "b 11 if true\nc\nc\n")
        self.assertIn(f"[breakpoint] main at {app}:11:5", entry.stderr)
        self.assertEqual(entry.stdout, invoke("run", "--engine", "mir", root / "app.sal").stdout)

    def test_linked_terminal_steps_across_modules_and_stops_on_library_panics_and_writes(self):
        root, unwind = self.linked_debug("unwind.sal", "panic on\ns\ns\no\nn\ns\nc\nbt\nlocals\nreload\nc\n")
        main, left, right = (str(root / name) for name in ("unwind.sal", "ward/left.sal", "ward/right.sal"))
        self.assertEqual((unwind.returncode, unwind.stdout), (1, "body\n"), unwind)
        steps = re.findall(r"\[(step|panic)\][^\n]*? (\S+) at (\S+?):(\d+):(\d+) ", unwind.stderr)
        self.assertEqual(steps, [("step", "main", main, "5", "5"), ("step", "ward.left::make", left, "7", "44"),
                                 ("step", "main", main, "6", "5"), ("step", "main", main, "7", "5"),
                                 ("step", "ward.right::check", right, "9", "58"),
                                 ("panic", "ward.right::check", right, "9", "58")])
        self.assertIn(f"#0 ward.right::check at {right}:9:58 (frame 3)\n#1 main at {main}:7:13 (frame 1)\n"
                      "(salus)   g: care.res::Guard = Guard { label: <masked> }\n  ok: bool = false\n", unwind.stderr)
        # 바뀐 바이트가 없으면 같은 판이다(여러 파일 핫 리로드는 아래 시험들).
        self.assertIn("source is unchanged", unwind.stderr)
        self.assertTrue(unwind.stderr.endswith(f"audit:unwound\n{right}:9:58: [E_RUNTIME] assertion failed\n"), unwind.stderr)
        _, tasks = self.linked_debug("tasks.sal", "b 7\nc\nwatch cell\nc\nbt\nc\n")
        clock = str(root / "care/clock.sal")
        self.assertEqual((tasks.returncode, tasks.stdout), (0, "timeout\n"), tasks)
        self.assertRegex(tasks.stderr, r"\[data breakpoint\] cell \(#\d+\) 0 -> 1 care\.clock::write at "
                                       + re.escape(clock) + r":15:10 \(task 3, frame \d+\)\n\(salus\) #0 care\.clock::write")
        # 디버거의 --trace-mir는 같은 파일 번호의 JSON 적중을 쓴다.
        _, traced = self.linked_debug("app.sal", "c\n", "--trace-mir", "--schedule", "store-first")
        self.assertEqual(traced.returncode, 0, traced)
        hits = [json.loads(line[4:]) for line in traced.stderr.splitlines() if line.startswith("hit {")]
        self.assertEqual({(hit["file"], hit["path"]) for hit in hits} >= {(1, str(root / "ward/left.sal")),
                                                                         (3, str(root / "ward/right.sal"))}, True)

    def test_linked_debug_pins_a_cooperative_schedule_and_rejects_changed_modules_before_any_stop(self):
        root = self.modules({
            "lib/race.sal": "module lib.race;\n\nexport fn increment(cell: AtomicI32) {\n    let previous = cell.load();\n"
                            "    cell.store(previous + 1);\n}\n\nexport async fn update(cell: AtomicI32) { increment(cell); }\n"})
        self.write("module app;\nimport lib.race;\nimport std.io;\n\nexport async fn main() -> i32 {\n"
                   "    let gate = io::read_line();\n    let cell = AtomicI32::new(0);\n    task::scope(async |s| {\n"
                   "        s.spawn(race::update(cell));\n        s.spawn(race::update(cell));\n    }).await;\n"
                   "    let count = cell.load();\n    assert(count == 2);\n    count\n}\n")
        fixture = root / "input.txt"
        fixture.write_text("GO|LINKED-INPUT-CANARY\n", encoding="utf-8")
        explored = invoke("run", "--engine", "mir", "--explore-schedules", "--fingerprint", "--input", fixture, self.source)
        report = json.loads(explored.stdout)
        self.assertEqual((report["status"], report["linked"]["debugger"]), ("panic", False))
        pinned = ["--schedule-path", report["failure"]["schedulePath"], "--expect-replay", report["fingerprint"],
                  "--input", fixture]
        race = str(root / "lib/race.sal")
        commands = "b 1:5 hit 2\npanic on\nc\nbt\nlocals\nc\nbt\nlocals\nc\n"
        debug = subprocess.run([str(BINARY), "debug", *map(str, pinned), str(self.source)], input=commands,
                               capture_output=True, text=True, timeout=10)
        self.assertEqual(debug.returncode, 1, debug)
        stops = re.findall(r"\[(breakpoint|panic)\][^\n]*? (\S+) at (\S+?):(\d+):\d+ \(task (\d+)", debug.stderr)
        # 두 번째 방문(작업 3)만 멈추고, 두 작업이 모두 0을 읽은 뒤 시작 소스의 단언이 실패한다.
        self.assertEqual(stops, [("breakpoint", "lib.race::increment", race, "5", "3"),
                                 ("panic", "main", str(self.source), "13", "1")])
        self.assertIn("  cell: AtomicI32 = <opaque>\n  previous: i32 = 0\n", debug.stderr)
        self.assertIn("  gate: str = <masked>\n", debug.stderr)
        self.assertIn("count: i32 = 1\n", debug.stderr)
        self.assertNotIn("LINKED-INPUT-CANARY", debug.stdout + debug.stderr)
        # 가져온 모듈을 바꾸면 결합 지문이 달라 디버거 배너·첫 정지·프로그램 효과 전에 거부한다.
        (root / "lib/race.sal").write_text((root / "lib/race.sal").read_text(encoding="utf-8") + "// edited\n",
                                           encoding="utf-8")
        changed = subprocess.run([str(BINARY), "debug", *map(str, pinned), str(self.source)], input=commands,
                                 capture_output=True, text=True, timeout=10)
        self.assertEqual((changed.returncode, changed.stdout, changed.stderr), (2, "", "salus: replay source has changed\n"))

    def test_linked_debug_record_saves_a_v2_session_and_keeps_terminal_wording(self):
        root, plain = self.linked_debug("app.sal", "c\n")
        state = root / "isolated key state"
        record = root / "debug.salrec"
        # 기록하는 세션도 같은 터미널 대화다. 끝까지 실행하면 v2 기록을 게시하고, 그 기록은 디버거 없이 같은 출력으로 재생한다.
        saved = subprocess.run([str(BINARY), "debug", "--record", str(record), str(root / "app.sal")], input="c\n",
                               capture_output=True, text=True, timeout=10, env=dict(os.environ, XDG_STATE_HOME=str(state)))
        self.assertEqual((saved.returncode, saved.stdout, saved.stderr), (0, plain.stdout, plain.stderr))
        self.assertEqual(record.read_bytes()[:8], b"SALREC02")
        again = self.recorded("replay", record, state=state)
        self.assertEqual((again.returncode, again.stdout), (0, plain.stdout.encode()), again.stderr)
        # 도움말은 소스 목록 명령과 FILE_ID:LINE 문법을 알린다.
        _, helped = self.linked_debug("app.sal", "help\nq\n")
        self.assertIn("  sources       list the linked source files and their FILE_IDs (0 is the entry source)\n",
                      helped.stderr)
        self.assertIn("  b FILE_ID:LINE [hit ...] [if ...] break on a line of a linked source", helped.stderr)
        # 단일 소스 프로그램의 배너와 중단점 문구는 이전과 같다.
        self.write("module solo;\nfn main() {\n    io::println(1);\n}\n")
        solo = subprocess.run([str(BINARY), "debug", str(self.source)], input="b 3\nb\nd 3\nb 0:3\nc\nc\n",
                              capture_output=True, text=True, timeout=10)
        self.assertEqual((solo.returncode, solo.stdout), (0, "1\n"))
        self.assertEqual(solo.stderr.replace("(salus) ", ""),
                         f"Salus debugger: {self.source}, 1 executable line. Type 'help' for commands; 'c' starts the "
                         "program.\nbreakpoint on line 3\nbreakpoints on line 3\ndeleted the breakpoint on line 3\n"
                         f"breakpoint on line 3\n[breakpoint] main at {self.source}:3:5 (task 1, frame 1)\n"
                         "[program finished]\n")

    def test_module_boundaries_and_unsupported_commands_fail_explicitly(self):
        root = self.modules({
            "lib/shape.sal": "module lib.shape;\nstruct Pair { a: i32; }\nexport fn leak() -> Pair { Pair { a: 1 } }\n"
                             "export fn take(p: [Pair; 1]) -> i32 { 0 }\n",
            "lib/opened.sal": "module lib.opened;\nexport enum Open { A }\nexport fn leak() -> Open { Open::A }\n",
            "lib/plain.sal": "module lib.plain;\nexport fn value() -> i32 { 7 }\n",
        })
        here = self.source
        for header, body, path, line, column, code in [
                # 비공개 구조체가 서명에 있는 공개 함수는 선언할 수 있지만 다른 모듈에서 부를 수 없다. 배열 원소도 본다.
                ("import lib.shape;", "let p = shape::leak();", here, 5, 13, "E_MODULE_PRIVATE"),
                ("import lib.shape;", "let n = shape::take(0);", here, 5, 13, "E_MODULE_PRIVATE")]:
            with self.subTest(header=header, body=body):
                self.entry(header, body)
                result = invoke("run", self.source)
                self.assertEqual((result.returncode, result.stdout), (1, ""))
                self.assertTrue(result.stderr.startswith(f"{path}:{line}:{column}: [{code}] "), result.stderr)
        # 공개 열거형의 값은 이제 경계를 넘는다. 한정 변형 패턴으로 받은 값을 검사한다.
        self.entry("import lib.opened;", "match opened::leak() { opened::Open::A => io::println(\"A\") }")
        self.assertEqual(invoke("run", self.source).stdout, "OUTPUT-CANARY\nA\n")
        self.entry("import lib.plain;", "io::println(plain::value());")
        source = self.source.read_bytes()
        # 디렉터리 없는 이름에는 모듈 디렉터리가 없으므로 현재 작업 디렉터리에서 모듈을 찾지 않는다.
        stdin = subprocess.run([str(BINARY), "check", "--stdin", "editor.sal"], input=source, capture_output=True,
                               cwd=root, timeout=5)
        self.assertEqual(stdin.returncode, 1)
        self.assertTrue(stdin.stderr.startswith(b"editor.sal:2:8: [E_MODULE_UNSUPPORTED] "), stdin.stderr)
        plain = subprocess.run([str(BINARY), "check", "--stdin", "editor.sal"], cwd=root, capture_output=True, timeout=5,
                               input=b"module solo;\nimport std.io;\nfn main() { io::println(1); }\n")
        self.assertEqual((plain.returncode, plain.stderr), (0, b""))
        state = root / "isolated key state"
        # 일반 debug(--trace-mir 포함)는 연결한 프로그램을 디버깅하며 키 디렉터리를 만들지 않는다.
        traced = subprocess.run([str(BINARY), "debug", "--trace-mir", str(self.source)], input="c\n", capture_output=True,
                                text=True, timeout=10, env=dict(os.environ, XDG_STATE_HOME=str(state)))
        self.assertEqual((traced.returncode, traced.stdout), (0, "OUTPUT-CANARY\n7\n"), traced)
        self.assertIn('hit {"point":', traced.stderr)
        self.assertIn('"file":1,', traced.stderr)
        self.assertFalse(state.exists())
        # 기록하는 디버그 세션은 다른 옵션과 함께 써도 시작한다. 첫 프롬프트에서 명령이 끝나면(EOF) 프로그램 효과 없이
        # 중단 기록만 남고, 그 기록은 결정적 재생에서 제외된다.
        for i, args in enumerate((("debug", "--record"), ("debug", "--trace-mir", "--trace-tasks", "--record"))):
            with self.subTest(args=args):
                record = root / f"session-{i}.salrec"
                result = subprocess.run([str(BINARY), *args, str(record), str(self.source)], capture_output=True, text=True,
                                        stdin=subprocess.DEVNULL, timeout=10,
                                        env=dict(os.environ, XDG_STATE_HOME=str(state)))
                self.assertEqual((result.returncode, result.stdout), (0, ""), result.stderr)
                self.assertTrue(result.stderr.endswith("(salus) \n[session ended]\n"), result.stderr)
                info = json.loads(self.recorded("replay", record, "--info", state=state).stdout)
                self.assertEqual((info["version"], info["interrupted"], info["events"]), (2, True, 0))
        # 로더를 거치지 않는 REPL은 가져온 모듈의 함수를 다른 함수로 해석하지 않는다.
        repl = subprocess.run([str(BINARY), "repl", str(self.source)], input=":quit\n", capture_output=True, text=True,
                              timeout=10)
        self.assertIn("[E_MODULE_UNSUPPORTED]", repl.stdout + repl.stderr)
        # 재현 지문은 가져온 모듈의 내용도 식별한다.
        explored = json.loads(invoke("run", "--explore-schedules", "--fingerprint", self.source).stdout)
        guard = ["--schedule-path", "v1", "--expect-replay", explored["fingerprint"]]
        self.assertEqual(invoke("run", *guard, self.source).stdout, "OUTPUT-CANARY\n7\n")
        (root / "lib/plain.sal").write_text("module lib.plain;\nexport fn value() -> i32 { 8 }\n", encoding="utf-8")
        changed = invoke("run", *guard, self.source)
        self.assertEqual((changed.returncode, changed.stdout, changed.stderr), (2, "", "salus: replay source has changed\n"))
        if os.name == "posix":
            self.git("init", "-q")
            self.revision()
            impact = self.impact("HEAD", status=1)
            self.assertIn("E_MODULE_UNSUPPORTED", {e["code"] for e in impact["errors"]})

    def test_linked_trace_mir_names_the_owner_file_in_every_backend_and_mode(self):
        # G2 연결 사례(review/g2-coverage/linked)를 구분자로 오해하기 쉬운 이름의 디렉터리에 복사해 쓴다.
        root = self.source.parent / 'dir "q" a:b\\c {x},y 검증 ✓'
        shutil.copytree(ROOT / "review/g2-coverage/linked", root)
        app, left, res, right = (str(root / n) for n in ("app.sal", "ward/left.sal", "care/res.sal",
                                                          "ward/right.sal"))
        plain = invoke("run", "--engine", "mir", app)
        self.assertEqual((plain.returncode, plain.stdout, plain.stderr), (0, "body\n", "audit:moved\n"))
        result = invoke("run", "--engine", "mir", "--trace-result", app)
        self.assertEqual(result.stderr, "audit:moved\nresult i32:12\n")
        traced = invoke("run", "--engine", "mir", "--trace-mir", "--trace-result", app)
        self.assertEqual((traced.returncode, traced.stdout), (0, "body\n"))
        hits, other = self.linked_hits(traced.stderr)
        self.assertEqual(other, ["audit:moved", "result i32:12"])
        paths = [app, left, res, right]
        self.assertTrue(all(paths[file] == path for _, file, path, _, _ in hits))
        # 세 파일의 twice는 같은 지점·행·열이며 파일 번호와 경로로만 구별된다. 시작 소스는 0번이다.
        self.assertEqual([(f, p) for point, f, p, row, col in hits if (point, row, col) == ("mir.arithmetic", 5, 18)],
                         [(0, app), (1, left), (3, right)])
        # left에서 만든 값은 right를 거쳐 app에서 해제되며, 소멸 적중은 생성 위치를 가리킨다.
        self.assertIn(("mir.drop.normal", 1, left, 7, 44), hits)
        native = self.native(app)
        self.assertEqual((native.returncode, native.stdout, native.stderr),
                         (0, "body\n", "audit:moved\n"))
        built = invoke("build", "-o", self.source.parent / "traced", "--trace-mir", "--trace-result", app)
        self.assertEqual((built.returncode, built.stderr), (0, ""))
        # 패닉 순서와 위치: right의 단언 뒤 left에서 만든 값의 되감기 해제, 그다음 패닉 파일의 진단이다.
        unwind = str(root / "unwind.sal")
        failed = invoke("run", "--engine", "mir", "--trace-mir", unwind)
        hits, other = self.linked_hits(failed.stderr)
        self.assertEqual(failed.returncode, 1)
        self.assertEqual(hits[-3:], [("panic.assert", 3, right, 9, 58), ("mir.drop.unwind", 1, left, 7, 44),
                                     ("mir.return", 2, res, 5, 16)])
        self.assertEqual(other, ["audit:unwound", f"{right}:9:58: [E_RUNTIME] assertion failed"])
        self.assertEqual(invoke("build", "-o", self.source.parent / "unwind", "--trace-mir", unwind).returncode, 0)
        # 상대 경로로 실행하면 진단과 같은 상대 경로를 쓴다. 프로젝트 entry는 프로젝트가 정한 절대 경로다.
        parent = self.source.parent
        relative = subprocess.run([str(BINARY), "run", "--engine", "mir", "--trace-mir", str(Path(root.name) / "app.sal")],
                                  cwd=parent, capture_output=True, text=True, timeout=12)
        names = ("app.sal", "ward/left.sal", "care/res.sal", "ward/right.sal")
        self.assertEqual({(f, p) for _, f, p, _, _ in self.linked_hits(relative.stderr)[0]},
                         {(i, str(Path(root.name) / n)) for i, n in enumerate(names)})
        (root / "app.salproj").write_text('entry "app.sal";\n', encoding="utf-8")
        project = invoke("run", "--engine", "mir", "--trace-mir", "--trace-result", root / "app.salproj")
        self.assertEqual((project.returncode, project.stdout, project.stderr), (0, "body\n", traced.stderr))
        from_project = invoke("build", "-o", parent / "project", "--trace-mir", "--trace-result", root / "app.salproj")
        self.assertEqual(from_project.returncode, 0, from_project.stderr)
        # 실행 파일은 경로를 상수로 담는다. 소스 디렉터리를 옮긴 뒤에도 VM과 같은 바이트를 쓴다.
        root.rename(parent / "moved")
        for binary, expected in (("traced", traced), ("project", traced), ("unwind", failed)):
            with self.subTest(binary=binary):
                ran = subprocess.run([parent / binary], capture_output=True, text=True, timeout=10)
                self.assertEqual((ran.returncode, ran.stdout, ran.stderr),
                                 (expected.returncode, expected.stdout, expected.stderr))
        (parent / "moved").rename(root)
        # 내장 모듈만 가져온 단일 파일은 이전 형식을 바이트 그대로 유지한다.
        self.write("module solo;\nimport std.io;\nfn main() { io::println(1 + 2); }\n")
        single = invoke("run", "--engine", "mir", "--trace-mir", self.source)
        self.assertEqual(single.stderr, "hit mir.arithmetic 3:27\nhit mir.return 3:13\n")
        self.assertEqual(self.native(self.source).stderr, "")
        legacy = invoke("build", "-o", parent / "solo", "--trace-mir", self.source)
        self.assertEqual(legacy.returncode, 0)
        self.assertEqual(subprocess.run([parent / "solo"], capture_output=True, text=True, timeout=10).stderr,
                         single.stderr)
        self.assertEqual(invoke("run", "--engine", "ast", "--trace-mir", app).returncode, 2)  # AST 실행기는 이전과 같이 거부한다.

    @unittest.skipUnless(os.name == "posix", "POSIX directory names")
    # 탐색 보고서(stdout)도 엄격한 UTF-8 JSON이다. UTF-8이 아닌 경로는 적중의 pathEncoding과 같은 16진 표기로
    # 쓰고, linked.sources는 문자열 배열 그대로 두며 그런 항목의 번호만 hexSources에 적는다.
    def test_linked_schedule_reports_keep_non_utf8_paths_reversible_on_success_and_panic(self):
        clang = os.environ.get("SALUS_CLANGXX") or "clang++"
        driver = self.source.parent / "report_paths.cpp"
        driver.write_text("""#include "trace_hit.hpp"
#include <iostream>
int main() {
    const std::string_view bad = "lib/bad\\xff\\xfe.sal", plain = "dir \\"q\\" \\xe2\\x9c\\x93\\xe2\\x80\\xa8/x.sal";
    std::cout << "{\\"linked\\":" << salus::linked_report({"app.sal", bad, plain}) << ",\\"failure\\":{"
              << salus::json_file_field(bad) << "}}\\n";
    std::cout << "{\\"linked\\":" << salus::linked_report({"app.sal", plain}) << ",\\"failure\\":{"
              << salus::json_file_field(plain) << "}}\\n";
}
""", encoding="utf-8")
        binary = self.source.parent / "report_paths"
        built = subprocess.run([clang, "-std=c++20", *(f"-I{ROOT / 'compiler/prototype' / d}" for d in ("", "frontend", "typeck", "mir", "codegen", "runtime", "cli")),
                                driver, BINARY.with_name("libsalus_rt.a"), "-o", binary],
                               capture_output=True, text=True, timeout=120)
        self.assertEqual(built.returncode, 0, built.stderr)
        raw = subprocess.run([binary], capture_output=True, timeout=10).stdout
        hexed, plain = [json.loads(line) for line in raw.decode("utf-8", errors="strict").split("\n")[:-1]]
        bad = b"lib/bad\xff\xfe.sal".hex()
        self.assertEqual(hexed, {"linked": {"debugger": False, "sources": ["app.sal", bad, "dir \"q\" ✓\u2028/x.sal"],
                                            "hexSources": [1]},
                                 "failure": {"file": bad, "fileEncoding": "hex"}})
        self.assertEqual(bytes.fromhex(hexed["linked"]["sources"][1]), b"lib/bad\xff\xfe.sal")
        # 유효한 경로만 있으면 이전 바이트 그대로다. 보고서의 U+2028은 적중 줄과 달리 이스케이프하지 않는다.
        self.assertEqual(raw.split(b"\n")[1], '{"linked":{"debugger":false,"sources":["app.sal","dir \\"q\\" ✓\u2028/x.sal"]},'
                         '"failure":{"file":"dir \\"q\\" ✓\u2028/x.sal"}}'.encode())
        self.assertEqual(plain["failure"], {"file": "dir \"q\" ✓\u2028/x.sal"})
        # 파일 시스템이 받으면 실제 이름으로 탐색 보고서의 성공·패닉 경로를 확인한다. APFS는 EILSEQ로 거부한다.
        root = os.path.join(os.fsencode(self.source.parent), b"bytes\xff")
        try:
            os.mkdir(root)
        except OSError:
            return
        os.mkdir(os.path.join(root, b"lib"))
        entry, library = os.path.join(root, b"app.sal"), os.path.join(root, b"lib/calc.sal")
        with open(library, "w", encoding="utf-8") as handle:
            handle.write("module lib.calc;\nexport fn divide(n: i32) -> i32 {\n    100 / n\n}\n")
        for body, status in (("let q = calc::divide(1); assert(q == 100);", 0), ("let q = calc::divide(0);", 1)):
            with self.subTest(status=status):
                with open(entry, "w", encoding="utf-8") as handle:
                    handle.write("module experiment;\nimport lib.calc;\nfn main() {\n    " + body + "\n}\n")
                explored = subprocess.run([os.fsencode(BINARY), b"run", b"--engine", b"mir", b"--explore-schedules",
                                           b"--trace-mir", b"--fingerprint", entry], capture_output=True, timeout=12)
                self.assertEqual(explored.returncode, status, explored.stderr)
                report = json.loads(explored.stdout.decode("utf-8", errors="strict"))
                self.assertEqual(report["linked"], {"debugger": False, "sources": [entry.hex(), library.hex()],
                                                    "hexSources": [0, 1]})
                hits = [json.loads(line[4:]) for line in explored.stderr.split(b"\n") if line.startswith(b"hit ")]
                self.assertTrue(hits and all(h["pathEncoding"] == "hex" and
                                             bytes.fromhex(h["path"]) == (entry, library)[h["file"]] for h in hits))
                if status:
                    self.assertEqual((report["failure"]["file"], report["failure"]["fileEncoding"],
                                      report["failure"]["line"]), (library.hex(), "hex", 3))
                    self.assertTrue(explored.stderr.endswith(library + b":3:9: [E_RUNTIME] i32 division by zero\n"),
                                    explored.stderr)
                else:
                    self.assertNotIn("failure", report)

    def test_linked_trace_mir_keeps_control_and_non_utf8_paths_on_one_json_line(self):
        names = [b"line\nbreak\ttab"]
        probe = os.path.join(os.fsencode(self.source.parent), b"probe\xff")
        try:
            os.mkdir(probe)
            names.append(b"bytes\xff\xfe")
        except OSError:
            pass  # APFS처럼 유효한 UTF-8 이름만 받는 파일 시스템이다.
        for name in names:
            with self.subTest(name=name):
                root = os.path.join(os.fsencode(self.source.parent), name)
                shutil.copytree(os.fsencode(ROOT / "review/g2-coverage/linked"), root)
                entry = os.path.join(root, b"app.sal")
                binary = os.path.join(root, b"traced")
                vm = subprocess.run([os.fsencode(BINARY), b"run", b"--engine", b"mir", b"--trace-mir", entry],
                                    capture_output=True, timeout=12)
                built = subprocess.run([os.fsencode(BINARY), b"build", b"-o", binary, b"--trace-mir", entry],
                                       capture_output=True, timeout=60)
                self.assertEqual(built.returncode, 0, built.stderr)
                native = subprocess.run([binary], capture_output=True, timeout=10)
                self.assertEqual((vm.returncode, vm.stdout), (0, b"body\n"))
                self.assertEqual(native.stderr, vm.stderr)
                lines = [line for line in vm.stderr.decode("ascii" if b"\xff" in name else "utf-8").splitlines()
                         if line.startswith("hit ")]
                self.assertEqual(len(lines), vm.stderr.count(b"\nhit ") + 1)
                left = os.path.join(root, b"ward/left.sal")
                for record in map(lambda line: json.loads(line[4:]), lines):
                    if record["file"] != 1:
                        continue
                    if b"\xff" in name:
                        self.assertEqual((record["path"], record["pathEncoding"]), (left.hex(), "hex"))
                    else:
                        self.assertEqual(os.fsencode(record["path"]), left)
                        self.assertNotIn("pathEncoding", record)

    def test_linked_trace_mir_follows_scheduler_choices_paths_and_emitted_ir(self):
        root = self.source.parent / "linked"
        shutil.copytree(ROOT / "review/g2-coverage/linked", root)
        tasks, clock, app = root / "tasks.sal", str(root / "care/clock.sal"), root / "app.sal"
        untraced = invoke("run", "--engine", "mir", "--trace-tasks", tasks)
        mixed = invoke("run", "--engine", "mir", "--trace-mir", "--trace-tasks", "--trace-result", tasks)
        hits, other = self.linked_hits(mixed.stderr)
        # 태스크 추적 줄, 감사, 표준 출력은 적중을 켜도 같다.
        self.assertEqual((mixed.stdout, other), (untraced.stdout, untraced.stderr.splitlines() + ["result i32:1"]))
        self.assertFalse(any(line.startswith("hit ") for line in untraced.stderr.splitlines()))
        # 스케줄러가 고른 타이머·취소·원자 쓰기의 위치는 가져온 모듈, 원자 읽기는 시작 소스다.
        chosen = [(p, f, row, col) for p, f, _, row, col in hits if p.startswith(("task.timer", "task.cancel", "task.seqcst"))]
        self.assertEqual(chosen, [("task.timer", 1, 10, 5), ("task.timer", 1, 6, 5), ("task.cancel", 1, 10, 5),
                                  ("task.seqcst-store", 1, 15, 10), ("task.seqcst-load", 0, 8, 10)])
        native = self.native(tasks)
        self.assertEqual(native.stdout, untraced.stdout)
        # 탐색 보고서는 stdout의 JSON 하나이고, 적중은 stderr에만 있다.
        explored = invoke("run", "--engine", "mir", "--explore-schedules", "--fingerprint", "--trace-mir", tasks)
        report = json.loads(explored.stdout)
        self.assertEqual((explored.returncode, report["status"]), (0, "complete"))
        self.assertEqual(report["linked"]["sources"], [str(tasks), clock, str(root / "care/res.sal")])
        explored_hits, explored_other = self.linked_hits(explored.stderr)
        self.assertEqual(explored_other, [])
        self.assertGreaterEqual(len(explored_hits), len(hits))
        path = report["outcomes"][0]["schedulePath"]
        guard = ["--schedule-path", path, "--expect-replay", report["fingerprint"]]
        fixed = invoke("run", "--engine", "mir", "--trace-mir", *guard, tasks)
        self.assertEqual(fixed.returncode, 0, fixed.stderr)
        built = invoke("build", "-o", root / "fixed", "--trace-mir", *guard, tasks)
        self.assertEqual(built.returncode, 0, built.stderr)
        replayed = subprocess.run([root / "fixed"], capture_output=True, text=True, timeout=10)
        self.assertEqual((replayed.stdout, replayed.stderr), (fixed.stdout, fixed.stderr))
        # 바뀐 의존 모듈은 적중을 쓰기 전에 재현을 거부한다.
        with open(clock, "a", encoding="utf-8") as handle:
            handle.write("// changed\n")
        stale = invoke("run", "--engine", "mir", "--trace-mir", *guard, tasks)
        self.assertEqual((stale.returncode, stale.stdout, stale.stderr), (2, "", "salus: replay source has changed\n"))
        # 스케줄러가 고른 실패(교착)도 원래 파일의 적중 뒤에 그 파일의 진단으로 끝난다.
        self.modules({"lib/wait.sal": "module lib.wait;\n"
                                      "export async fn stuck(c: Channel<i32>) -> i32 {\n    c.recv().await\n}\n"})
        self.write("module experiment;\nimport lib.wait;\n"
                   "export async fn main() -> i32 {\n    let c = channel::bounded(1);\n    wait::stuck(c).await\n}\n")
        wait = str(self.source.parent / "lib/wait.sal")
        stuck = invoke("run", "--engine", "mir", "--trace-mir", self.source)
        hits, other = self.linked_hits(stuck.stderr)
        self.assertEqual(stuck.returncode, 1)
        self.assertEqual(hits[-1], ("task.await-suspend", 1, wait, 3, 7))
        self.assertEqual(len(other), 1)
        self.assertTrue(other[0].startswith(f"{wait}:3:7: [E_RUNTIME] task deadlock"), other)
        binary = self.source.parent / "stuck"
        self.assertEqual(invoke("build", "-o", binary, "--trace-mir", self.source).returncode, 0)
        ran = subprocess.run([binary], capture_output=True, text=True, timeout=10)
        self.assertEqual((ran.returncode, ran.stderr), (1, stuck.stderr))
        pooled = subprocess.run([binary, "--job-workers", "2"], capture_output=True, text=True, timeout=10)
        self.assertEqual(pooled.returncode, 2)
        self.assertIn("MIR hit traces require the reference executor", pooled.stderr)
        # 적중 호출과 위치 인식 래퍼는 --trace-mir에서만 방출한다. 소멸 훅은 생성 파일마다 하나다.
        # 태스크 모듈의 진입 래퍼는 이전 적중 훅과 위치 인식 훅 자리를 따로 받는다. 연결한 모듈은 위치 인식 훅만 넘긴다.
        hooks = r"call i32 @salus_tasks_main_native\(.*, i32 [01], ptr (\S+), ptr (\S+), ptr \S+, ptr null, ptr null, ptr @\.str\.\d+, i64 \d+\)"
        for target, wrapper in ((tasks, True), (app, False)):
            with self.subTest(target=target.name):
                quiet = invoke("emit-llvm", target).stdout
                loud = invoke("emit-llvm", "--trace-mir", target).stdout
                self.assertNotRegex(quiet, r"salus_hit|salus\.drop_hit|salus_tasks_main_located")
                self.assertIn("@salus_hit_at(", loud)
                self.assertNotIn("@salus_hit(", loud)
                if wrapper:
                    self.assertEqual(re.search(hooks, quiet).groups(), ("null", "null"))
                    self.assertEqual(re.search(hooks, loud).groups(), ("null", "@salus_hit_at"))
        loud = invoke("emit-llvm", "--trace-mir", app).stdout
        # left(1)와 right(3)만 Guard를 만든다. 정의 모듈 care.res(2)와 시작 소스(0)에는 생성 위치가 없다.
        self.assertEqual(re.findall(r"define internal void (@salus\.drop_hit[.\w]*)", loud),
                         ["@salus.drop_hit.1", "@salus.drop_hit.3"])

    def test_exported_nominal_types_cross_modules_in_every_engine_and_project_command(self):
        root = self.modules(self.NOMINAL_MODULES)
        full = (
            "module experiment;\nimport clinic.model;\nimport ward.left;\nimport ward.right;\nimport lab.specimen;\n"
            "struct Sample { id: i32; dose: i32; }\nenum Mode { On, Off }\n"
            # 지역 Sample과 두 모듈의 Sample은 서로 다른 세 타입이다. 한정하지 않은 이름은 이 파일의 선언이다.
            "fn mine(s: Sample) -> i32 { s.id + s.dose }\n"
            # 다이아몬드: left가 만든 model 값을 right가 받는다. 구조체 필드와 중첩 배열에도 한정 타입이 있다.
            "fn rows(b: model::Batch) -> i32 {\n    var t: i32 = 0;\n"
            "    for row in b.rows { for s in row { t += right::dose_of(s); } }\n    t + right::score(b.last)\n}\n"
            "fn kind(e: model::Event) -> i32 {\n    if let model::Event::Count(n) = e { return n; }\n    0\n}\n"
            "fn main() {\n"
            "    io::println(mine(Sample { id: 1, dose: 2 }) + specimen::make(5).dose);\n"
            "    let s = left::admit(4);\n    io::println(s.id);\n    io::println(right::dose_of(s));\n"
            "    io::println(rows(left::batch()));\n"
            "    let events: [model::Event; 3] = [model::Event::Idle, model::Event::Count(6), "
            "model::Event::Reading { id: 2, value: 3 }];\n"
            "    var total: i32 = 0;\n    for e in events { total += right::score(e); }\n    io::println(total);\n"
            "    io::println(kind(model::Event::Count(11)));\n"
            "    while let model::Event::Count(n) = model::Event::Count(12) { io::println(n); break; }\n"
            "    let model::Event::Reading { value, .. } = (model::Event::Reading { id: 1, value: 13 }) else { return; };\n"
            "    io::println(value);\n"
            # 비공개 필드가 있는 값은 그 모듈의 함수가 만들고, 받는 쪽은 공개 필드를 읽고 통째로 넘긴다.
            "    let sealed = model::seal(5);\n    io::println(sealed.id);\n    io::println(model::code(sealed));\n"
            # 비공개 타입의 필드가 있어도 공개 구조체를 통째로 넘기는 일은 막지 않는다.
            "    io::println(model::weigh(model::vault()));\n"
            "    let n = match model::slot(3) { model::Slot::Empty => 0, model::Slot::Full(_) => 1, "
            "model::Slot::Named { n, .. } => n };\n    io::println(n);\n"
            "    match task::Priority::High { task::Priority::High => io::println(\"high\"), _ => io::println(\"other\") }\n"
            "    match Mode::Off { Mode::On => io::println(\"on\"), Mode::Off => io::println(\"off\") }\n}\n"
            "#[test]\nfn forwarded_values_keep_their_module() {\n"
            "    assert(right::dose_of(left::admit(2)) == 20);\n"
            "    assert(right::score(left::batch().last) == 56);\n}\n")
        self.write(full)
        expected = "8\n4\n40\n86\n12\n11\n12\n13\n5\n15\n2\n3\nhigh\noff\n"
        self.assertEqual(invoke("check", self.source).returncode, 0)
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, expected, ""))
        native = self.native(self.source)
        self.assertEqual((native.returncode, native.stdout, native.stderr), (0, expected, ""))
        # 다른 모듈을 거쳐 받은 값은 그 정의 모듈을 직접 가져오지 않아도 추론하고 공개 필드를 읽는다.
        self.entry("import ward.left;\nimport ward.right;",
                   "let s = left::admit(3); io::println(s.dose + right::dose_of(left::admit(1)));")
        self.assertEqual(invoke("run", self.source).stdout, "OUTPUT-CANARY\n40\n")
        # 프로젝트의 test·verify와 편집기의 저장 경로 검사도 같은 연결 규칙을 쓴다.
        self.write(full + "#[test]\nfn reading() {\n"
                   "    let model::Event::Reading { id, value } = left::batch().last else { assert(false); };\n"
                   "    assert(id == 7 && value == 8);\n}\n")
        report = self.suite("--engines=both")
        self.assertEqual([(c["name"], c["status"]) for c in report["cases"]],
                         [("forwarded_values_keep_their_module", "passed"), ("reading", "passed")])
        proj = root / "nominal.salproj"
        proj.write_text('entry "case.sal";\n', encoding="utf-8")
        self.assertEqual(invoke("run", proj).stdout, expected)
        verified = invoke("verify", proj)
        self.assertEqual(verified.returncode, 0, verified)
        self.assertIn("2 passed, 0 failed", verified.stdout)
        buffer = self.source.read_bytes()
        stdin = subprocess.run([str(BINARY), "check", "--stdin", str(self.source)], input=buffer,
                               capture_output=True, timeout=5)
        self.assertEqual((stdin.returncode, stdin.stderr), (0, b""))
        wrong = subprocess.run([str(BINARY), "check", "--stdin", str(self.source)], capture_output=True, timeout=5,
                               input=buffer.replace(b"value == 8", b"value == model::Event::Idle"))
        self.assertIn(b"[E_TYPE]", wrong.stderr)
        # 포맷터는 한정 타입·생성자·패턴을 그대로 두고 두 번 적용해도 같다.
        for name in ("ward/left.sal", "ward/right.sal"):
            formatted = self.fmt((root / name).read_bytes())
            self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
            self.assertEqual(self.fmt(formatted.stdout).stdout, formatted.stdout)
            self.assertIn(b"model::Event::", formatted.stdout)
        self.assertIn(b"-> model::Batch", self.fmt((root / "ward/left.sal").read_bytes()).stdout)
        # 로더를 거치지 않는 편집기 탐색은 실패하지 않고, REPL은 다른 이름으로 해석하지 않고 거부한다.
        self.assertEqual(self.inspect(self.source.read_text(encoding="utf-8"))["version"], 1)
        repl = subprocess.run([str(BINARY), "repl", str(self.source)], input=":quit\n", capture_output=True, text=True,
                              timeout=10)
        self.assertIn("[E_MODULE_UNSUPPORTED]", repl.stdout + repl.stderr)

    def test_module_qualifier_wins_over_a_foreign_enum_with_the_same_name(self):
        # other가 한정자 `model`과 같은 이름의 열거형을 공개해도 `model::이름`은 model 모듈의 공개 항목이다.
        self.modules({
            "model.sal": ("module model;\nexport struct Point { export x: i32; }\nexport enum Shape { Dot, Size(i32) }\n"
                          "export fn make() -> Point { Point { x: 5 } }\n"),
            "other.sal": "module other;\nexport enum model { Value, Pair(i32), Rec { v: i32 } }\n",
        })
        header = "import model;\nimport other;"
        line = self.entry(header, (
            "let p: model::Point = model::Point { x: 3 };\n    let s = model::Shape::Size(4);\n"
            "    let o = other::model::Pair(2);\n"
            "    let n = match s { model::Shape::Dot => 0, model::Shape::Size(k) => k };\n"
            "    let m = match o { other::model::Pair(k) => k, _ => 0 };\n"
            "    io::println(p.x + model::make().x + n + m);"))
        for engine in ("ast", "mir"):
            run = invoke("run", "--engine", engine, self.source)
            self.assertEqual((run.returncode, run.stdout, run.stderr), (0, "OUTPUT-CANARY\n14\n", ""))
        # 실제로 없는 항목은 모듈 쪽 진단이고, 다른 모듈의 열거형 힌트로 바뀌지 않는다. 한정하지 않은 이름의 힌트는 남는다.
        for body, column, code, text in [
            ("let p = model::Rec { v: 1 };", 13, "E_NAME", "module `model` has no struct or enum `Rec`"),
            ("let p = model::Pair(1);", 13, "E_NAME", "module `model` has no function `Pair`"),
            ("let p = model::Value;", 13, "E_SYNTAX", "qualified function path `model::Value` requires an argument list"),
            ("let x: model = other::model::Value;", 12, "E_NAME", "exports it as `other::model`"),
            ("match other::model::Value { model::Value => io::println(1), _ => io::println(0) }", 33, "E_TYPE",
             "expected a variant of `other::model`, got `model::Value`"),
        ]:
            with self.subTest(body=body):
                self.entry(header, body)
                bad = invoke("check", self.source)
                self.assertEqual((bad.returncode, bad.stdout), (1, ""))
                self.assertTrue(bad.stderr.startswith(f"{self.source}:{line}:{column}: [{code}] "), bad.stderr)
                self.assertIn(text, bad.stderr)
                if "other" not in body: self.assertNotIn("other::model", bad.stderr)

    def test_imported_destructors_and_failures_unwind_identically_across_modules(self):
        root = self.modules({"clinic/guard.sal": (
            "module clinic.guard;\n"
            "export struct Guard { export label: str; ~Guard() { trace::audit(self.label); } }\n"
            "export enum Held { Nothing, One(Guard) }\n"
            "export fn make(label: str) -> Guard { Guard { label } }\n"
            "export fn weigh(g: Guard, n: i32) -> i32 {\n    n * 1000000000\n}\n")})
        library = root / "clinic/guard.sal"
        program = ("module experiment;\nimport clinic.guard;\nfn main() {\n    let outer = guard::make(\"outer\");\n"
                   "    let held = guard::Held::One(guard::make(\"held\"));\n    io::println(\"before\");\n"
                   "    io::println(guard::weigh(guard::make(\"inner\"), ARG));\n"
                   "    if let guard::Held::One(g) = held { io::println(g.label); }\n}\n"
                   "#[test]\nfn heavy() {\n    let g = guard::make(\"test\");\n"
                   "    let w = guard::weigh(guard::make(\"arg\"), 5);\n}\n")
        overflow = f"{library}:6:7: [E_RUNTIME] i32 overflow in `*`\n"
        for argument, status, stdout, stderr in (
                ("1", 0, "before\n1000000000\nheld\n", "audit:inner\naudit:held\naudit:outer\n"),
                ("3", 1, "before\n", "audit:inner\naudit:held\naudit:outer\n" + overflow)):
            with self.subTest(argument=argument):
                self.write(program.replace("ARG", argument))
                for engine in ("ast", "mir"):
                    run = invoke("run", "--engine", engine, self.source)
                    self.assertEqual((run.returncode, run.stdout, run.stderr), (status, stdout, stderr))
                native = self.native(self.source)
                self.assertEqual((native.returncode, native.stdout, native.stderr), (status, stdout, stderr))
        report = self.suite("--engines=both", status=1)
        self.assertEqual(report["cases"][0]["failure"]["origin"], {"file": str(library), "line": 6, "column": 7})

    def test_inspect_hints_only_for_a_single_missing_module_declaration(self):
        prefix = "\ufeff/* 한😀 */ "
        for code in ("fn main() {}", "async fn main() {}", "export struct A;", "enum E { A }",
                     "#[test] fn check_it() {}", "import example; fn f() { missing(); }"):
            with self.subTest(code=code):
                at = self.inspect(prefix + code)["missingModule"]
                self.assertEqual(at, {"line": 0, "character": len(prefix.encode("utf-16-le")) // 2})
                self.assertNotIn("missingModule", self.inspect(prefix + "module demo;\n" + code))
        for code in ("", "// comment", "mod demo; fn main() {}", "module ; fn main() {}",
                     "import only;", "fn main() {} module late;", "fn bad() { let x = ; }"):
            self.assertNotIn("missingModule", self.inspect(code))
        self.assertEqual(self.inspect("// 😀\r\n  fn f() {}")["missingModule"], {"line": 1, "character": 2})

    def test_impact_tracks_checked_callers_contracts_and_cross_file_ids_in_commits(self):
        self.git("init", "-q")
        source = '''module capacity;
fn leaf(n: i32) -> bool { n > 0 }
fn indirect(n: i32) -> bool { if n < 1 { leaf(n) } else { bounce(n - 1) } }
fn bounce(n: i32) -> bool { indirect(n) }
#[req("REQ")] #[risk_control("RC", hazard="HZ")] fn accept(n: i32) -> i32 pre(indirect(n)) { n }
#[test] fn local_case() { let x = accept(2); }
fn plain() -> str { "OUTPUT-CANARY" }
#[test] fn plain_case() { let s = plain(); }'''
        self.write(source)
        root = self.source.parent
        extra = root / "nested"
        extra.mkdir()
        (extra / "other.sal").write_text('module other; #[verifies("RC")] #[test] fn local_case() { assert(false); }')
        for hidden in (".cache", "node_modules"):
            (root / hidden).mkdir()
            (root / hidden / "broken.sal").write_text("malformed")
        (root / "link.sal").symlink_to(extra / "other.sal")
        base = self.revision()
        self.write(source.replace("n > 0", "n >= 0").replace("fn plain()", "/* shifted */\nfn plain()"))
        head = self.revision()
        self.write("staged buffer")
        self.git("add", "case.sal")
        self.write("unstaged buffer")
        dirty = self.git("status", "--porcelain")
        report = self.impact(base + ".." + head)
        self.assertEqual((report["base"], report["head"]), (base, head))
        self.assertEqual([(c["kind"], c["after"]["name"]) for c in report["changes"]], [("modified", "leaf")])
        self.assertEqual([e["id"] for e in report["ids"]], ["RC", "REQ"])
        self.assertEqual(report["ids"][0]["after"], {"requirement": False, "hazards": ["HZ"], "hasTests": True})
        self.assertEqual([(s["file"], s["name"]) for s in report["retest"]],
                         [("case.sal", "local_case"), ("nested/other.sal", "local_case")])
        self.assertNotIn("OUTPUT-CANARY", str(report))
        self.assertEqual(self.impact("HEAD"), report)
        self.assertEqual(self.git("status", "--porcelain"), dirty)
        self.assertEqual(self.source.read_text(), "unstaged buffer")
        scoped = self.impact("HEAD", target=self.source)
        self.assertEqual([s["file"] for s in scoped["retest"]], ["case.sal"])
        self.assertEqual(self.impact("HEAD..HEAD")["changes"], [])

    def test_impact_follows_renames_deletions_and_both_versions_of_links(self):
        self.git("init", "-q")
        root = self.source.parent
        self.write('module api; #[req("OLD")] #[risk_control("RC", hazard="H1")] fn measure() {}')
        tests = root / "units.sal"
        tests.write_text('module units; #[test] #[verifies("OLD")] fn legacy() {}\n'
                         '#[test] #[verifies("RC")] fn removed() {}')
        moved = root / "old file.sal"
        moved.write_text('module floating; #[test] #[verifies("RC")] fn movable() {}')
        base = self.revision()
        initial = self.impact(base)
        self.assertIsNone(initial["base"])
        self.assertEqual({c["kind"] for c in initial["changes"]}, {"added"})
        dest = root / "새 [%] '$'\nfile.sal"
        self.git("mv", moved.name, dest.name)
        self.write('module api; #[req("NEW")] #[risk_control("RC", hazard="H2")] fn measure() {}')
        tests.write_text('module units; #[test] #[verifies("OLD")] fn legacy() {}\n'
                         '#[test] #[verifies("NEW")] fn fresh() {}')
        head = self.revision()
        report = self.impact(base + ".." + head)
        changed = {c["kind"]: c for c in report["changes"]}
        self.assertEqual(set(changed), {"added", "modified", "moved", "removed"})
        self.assertEqual((changed["moved"]["before"]["file"], changed["moved"]["after"]["file"]), (moved.name, dest.name))
        self.assertEqual((changed["removed"]["before"]["name"], changed["removed"]["after"]), ("removed", None))
        ids = {e["id"]: e for e in report["ids"]}
        self.assertEqual((ids["OLD"]["before"]["requirement"], ids["OLD"]["after"]["requirement"]), (True, False))
        self.assertEqual((ids["RC"]["before"]["hazards"], ids["RC"]["after"]["hazards"]), (["H1"], ["H2"]))
        self.assertEqual({(t["name"], t["file"]) for t in report["retest"]},
                         {("legacy", "units.sal"), ("fresh", "units.sal"), ("movable", dest.name)})
        added = self.impact("HEAD", target=dest)
        self.assertEqual((added["changes"][0]["kind"], added["retest"][0]["file"]), ("added", dest.name))
        removed = self.impact("HEAD", target=moved)
        self.assertEqual((removed["changes"][0]["kind"], removed["retest"]), ("removed", []))

    def test_impact_uses_merge_base_and_ignores_pure_source_reformatting(self):
        self.git("init", "-q")
        self.write("module a; fn one() -> i32 { 1 } fn two() -> i32 { 2 }")
        base = self.revision()
        self.git("checkout", "-qb", "topic")
        self.write("module a; fn two() -> i32 { 3 } fn one() -> i32 { 1 }")
        right = self.revision()
        self.git("checkout", "-qb", "other", base)
        self.write("module a; fn one() -> i32 { 0 } fn two() -> i32 { 2 }")
        left = self.revision()
        report = self.impact("other...topic")
        self.assertEqual((report["base"], report["head"]), (base, right))
        self.assertEqual([c["after"]["name"] for c in report["changes"]], ["two"])
        self.assertEqual([c["after"]["name"] for c in self.impact(left + ".." + right)["changes"]], ["one", "two"])
        self.write("module a; fn two() -> i32 { /* changed comment only */ 2 }\nfn one() -> i32 { 0 }")
        self.revision()
        same = self.impact("HEAD")
        self.assertEqual((same["changes"], same["ids"], same["retest"]), ([], [], []))

    def test_impact_distinguishes_a_missing_shallow_parent_from_an_initial_commit(self):
        self.git("init", "-q")
        self.write("module a; fn first() {}")
        self.revision()
        self.write("module a; fn second() {}")
        self.revision()
        with tempfile.TemporaryDirectory() as temp:
            clone = Path(temp) / "shallow"
            self.git("clone", "-q", "--no-local", "--depth=1", str(self.source.parent), str(clone))
            error = self.impact("HEAD", target=clone, status=2)
            self.assertEqual((error["errors"][0]["code"], error["retest"]), ("E_IMPACT_GIT", []))
            self.assertEqual(self.impact("HEAD..HEAD", target=clone)["changes"], [])

    def test_impact_serializes_git_paths_that_cannot_be_represented_in_utf8(self):
        self.git("init", "-q")
        self.write("module names; #[test] fn t() {}")
        blob = self.git("hash-object", "-w", "case.sal")
        name = b"byte-\xff.sal"
        record = b"100644 blob " + blob.encode("ascii") + b"\t" + name + b"\0"
        tree = subprocess.run(["git", "-C", str(self.source.parent), "mktree", "-z"], input=record,
                              check=True, capture_output=True).stdout.decode("ascii").strip()
        commit = self.git("commit-tree", tree, "-m", "raw name")
        report = self.impact(commit)
        for site in (report["changes"][0]["after"], report["retest"][0]):
            self.assertEqual((site["fileEncoding"], bytes.fromhex(site["file"])), ("hex", name))

    def test_impact_reports_unreadable_revisions_and_rejects_incomplete_selection(self):
        self.write("not tracked")
        self.assertEqual(self.impact("HEAD", status=2)["errors"][0]["code"], "E_IMPACT_GIT")
        self.git("init", "-q")
        self.write('module base; fn helper() {}')
        self.revision()
        self.write('module base; fn helper() { absent(); }')
        bad = self.revision()
        for span in ("HEAD", "HEAD..HEAD^"):
            report = self.impact(span, status=1)
            self.assertEqual([(e["revision"], e["file"], e["code"]) for e in report["errors"]], [(bad, "case.sal", "E_NAME")])
            self.assertEqual((report["changes"], report["ids"], report["retest"]), ([], [], []))
        self.assertEqual(self.impact("NO-SUCH-REV", status=2)["errors"][0]["code"], "E_IMPACT_GIT")
        self.assertEqual(self.impact("HEAD", target=self.source.with_name("untracked.sal"), status=2)["errors"][0]["code"], "E_IMPACT_GIT")
        for args in (("--impact",), ("--impact", "--json"), ("--impact", "HEAD", "--requirements", "ids")):
            self.assertEqual(invoke("trace", *args).returncode, 2)

    def test_impact_attributes_each_retest_to_the_changed_function_that_reaches_it(self):
        self.git("init", "-q")
        source = '''module split;
#[req("A")] fn alpha() -> i32 { 10 }
#[req("B")] fn beta() -> i32 { 20 }
#[test] #[verifies("A")] fn only_alpha() {}
#[test] #[verifies("B")] fn only_beta() {}
#[test] fn calls_both() { let n = alpha() + beta(); }'''
        self.write(source)
        self.revision()
        self.write(source.replace("10", "11").replace("20", "22"))
        self.revision()
        report = self.impact("HEAD")
        per_function = {c["after"]["name"]: (c["ids"], [s["name"] for s in c["retest"]]) for c in report["changes"]}
        self.assertEqual(per_function, {"alpha": (["A"], ["calls_both", "only_alpha"]),
                                        "beta": (["B"], ["calls_both", "only_beta"])})
        self.assertEqual([s["name"] for s in report["retest"]], ["calls_both", "only_alpha", "only_beta"])

    def test_impact_handles_implicit_destructor_calls_and_module_layout_changes(self):
        self.git("init", "-q")
        source = '''module resources;
fn note() { io::println("old"); }
struct Guard { label: str; ~Guard() { note(); } }
#[req("REQ-DROP")] fn use_guard() { let guard = Guard { label: "label" }; }
#[test] fn lifetime() { use_guard(); }
#[test] fn unrelated() {}'''
        self.write(source)
        self.revision()
        self.write(source.replace('"old"', '"new"'))
        self.revision()
        report = self.impact("HEAD")
        self.assertEqual([c["after"]["name"] for c in report["changes"]], ["note"])
        self.assertEqual(([i["id"] for i in report["ids"]], [t["name"] for t in report["retest"]]), (["REQ-DROP"], ["lifetime"]))
        self.write(self.source.read_text().replace("module resources", "module renamed"))
        self.revision()
        context = self.impact("HEAD")
        self.assertEqual({c["kind"] for c in context["changes"]}, {"module"})
        self.assertEqual({s["name"] for s in context["retest"]}, {"lifetime", "unrelated"})

    def test_trace_joins_checked_files_and_compares_only_the_selected_tests(self):
        self.write('''module suite;
/* #[verifies("COMMENT")] */
#[test] #[verifies("REQ-1", "RC-9")] fn first() { io::println("TRACE-OUTPUT-CANARY"); }
#[verifies("RC-9")] #[test] fn second() { assert(false); }
#[test] fn other() { assert(false); }''')
        implementation = self.source.with_name("z.sal")
        implementation.write_text('''module implementation;
#[req("REQ-1")] #[risk_control("RC-9", hazard = "HZ-2")] export fn alpha() {}
#[req("REQ-1")] fn beta() {}''')
        inventory = self.source.with_suffix(".txt")
        inventory.write_bytes(b"\xef\xbb\xbf  REQ-1\r\n\r\nREQ-1\n")
        args = ("--requirements", inventory)
        target = self.source.parent
        for hidden in (".cache", "node_modules"):
            (target / hidden).mkdir()
            (target / hidden / "unused.sal").write_text("not a module")
        report = self.trace_report(*args, target=target)
        self.assertTrue(report["allInputsChecked"])
        self.assertEqual(report["errors"], [])
        self.assertEqual(self.trace_report(*args, target=target), report)
        risk, req = report["rows"]
        self.assertEqual((risk["id"], risk["kind"], risk["hazard"]), ("RC-9", "risk_control", "HZ-2"))
        self.assertEqual([(t["name"], t["file"], t["line"]) for t in risk["tests"]],
                         [("first", str(self.source), 3), ("second", str(self.source), 4)])
        self.assertEqual((req["id"], req["kind"], req["inventory"]["line"]), ("REQ-1", "requirement", 1))
        self.assertEqual([i["name"] for i in req["implementations"]], ["alpha", "beta"])
        self.assertEqual([i["name"] for i in req["tests"]], ["first"])
        self.assertNotIn("TRACE-OUTPUT-CANARY", str(report))
        actual = self.suite("--engines=both", "--verifies", "RC-9", status=1, target=target)
        self.assertEqual([(t["name"], t["status"], t["verifies"]) for t in actual["cases"]],
                         [("first", "passed", ["RC-9", "REQ-1"]), ("second", "failed", ["RC-9"])])
        self.assertEqual(actual["cases"][1]["failure"]["code"], "E_RUNTIME")
        self.assertNotIn("TRACE-OUTPUT-CANARY", str(actual))
        selected = self.suite("--filter", "first", "--verifies", "REQ-1", target=target)["cases"]
        self.assertEqual([t["name"] for t in selected], ["first"])
        self.assertEqual(self.suite("--list", "--verifies", "rc-9", status=1)["errors"][0]["code"], "E_TEST_NONE")

    def test_trace_reports_orphans_public_functions_and_conflicting_hazards(self):
        self.write('''module graph;
#[req("S1")] #[risk_control("R1", hazard="H1")] export fn one() {}
#[risk_control("R1", hazard="H2")] fn two() {}
export fn unlinked() {}
#[test] #[verifies("ORPHAN", "R1")] fn verify() {}''')
        inventory = self.source.with_suffix(".ids")
        inventory.write_text("EXTERNAL\n")
        report = self.trace_report("--requirements", inventory, status=1)
        self.assertTrue(report["allInputsChecked"])
        self.assertEqual({(i["code"], i.get("id"), i["line"]) for i in report["errors"]}, {
            ("E_TRACE_PUBLIC", None, 4), ("E_TRACE_CONFLICT", "R1", 3),
            ("E_TRACE_IMPLEMENTATION", "EXTERNAL", 1), ("E_TRACE_TEST", "EXTERNAL", 1),
            ("E_TRACE_IMPLEMENTATION", "ORPHAN", 5), ("E_TRACE_TEST", "S1", 2)})
        self.assertEqual(next(i for i in report["errors"] if i.get("id") == "EXTERNAL")["file"], str(inventory))
        for first, second in (("req", "risk"), ("risk", "req")):
            attrs = {"req": '#[req("S1")]', "risk": '#[risk_control("S1", hazard="H1")]'}
            self.write(f'module collide; {attrs[first]} fn a() {{}} {attrs[second]} fn b() {{}} '
                       '#[test] #[verifies("S1")] fn t() {}')
            inventory.write_text("S1\n")
            errors = self.trace_report("--requirements", inventory, status=1)["errors"]
            self.assertEqual([(i["code"], i["name"]) for i in errors],
                             [("E_TRACE_CONFLICT", "a" if first == "risk" else "b")])

    def test_trace_distinguishes_missing_input_invalid_source_and_absent_links(self):
        self.write('module implementation; #[req("R")] fn helper() {}')
        target = self.source.parent
        self.source.with_name("z.sal").write_text('module invalid; fn bad() { unknown(); }')
        report = self.trace_report(target=target, status=1)
        self.assertFalse(report["allInputsChecked"])
        self.assertEqual([e["code"] for e in report["errors"]], ["E_NAME"])
        inventory = target / "list"
        io = self.trace_report("--requirements", inventory, target=target, status=2)
        self.assertFalse(io["allInputsChecked"])
        self.assertEqual([e["code"] for e in io["errors"]], ["E_TRACE_IO", "E_NAME"])
        inventory.write_text("R\nnot an ID\n")
        invalid = self.trace_report("--requirements", inventory, status=1)
        self.assertEqual([(e["file"], e["line"], e["code"]) for e in invalid["errors"]],
                         [(str(inventory), 2, "E_TRACE_INVENTORY")])
        self.write('module unlinked; fn main() {}')
        self.assertEqual(self.trace_report(status=1)["errors"][0]["code"], "E_TRACE_EMPTY")
        for args in (("trace", "--requirements"), ("trace", "--json", "--json"), ("test", "--verifies", "-x")):
            self.assertEqual(invoke(*args).returncode, 2)

    def test_trace_attributes_validate_roles_and_remain_visible_while_editing(self):
        for declaration in (
            '#[req("")] fn t() {}', '#[req("a b")] fn t() {}', '#[req(7)] fn t() {}',
            '#[risk_control("R")] fn t() {}', '#[risk_control("R", other="H")] fn t() {}',
            '#[verifies("R")] fn t() {}', '#[verifies()] #[test] fn t() {}',
            '#[test] #[req("R")] fn t() {}', '#[req("R")] struct S {}',
            '#[req("R")] #[risk_control("R", hazard="H")] fn t() {}',
            '#[verifies("R", "R")] #[test] fn t() {}'):
            with self.subTest(declaration=declaration):
                self.write("module bad; " + declaration)
                self.assertEqual(self.trace_report(status=1)["errors"][0]["code"], "E_SYNTAX")
        source = 'module edit; #[verifies("R")] #[test] fn broken() { missing + ; }\n#[test] fn next() {}'
        found = [(s["name"], s.get("verifies")) for s in self.inspect(source)["symbols"] if s.get("test")]
        self.assertCountEqual(found, [("broken", ["R"]), ("next", None)])
        example = ROOT / "examples/traceability.sal"
        self.assertEqual(invoke("fmt", "--check", example).returncode, 0)
        self.assertEqual(invoke("run", example).stdout, "true\n")
        report = self.suite("--verifies", "RC-CAPACITY", "--engines=both", target=example)
        self.assertEqual([case["status"] for case in report["cases"]], ["passed", "passed"])

    def test_unit_runner_discovers_attributes_and_keeps_program_entry_separate(self):
        self.write('''module tests;
/* #[test] fn commented() {} */
fn main() { io::println("ordinary main"); }
fn helper() -> str { "#[test] fn in_string() {}" }
#[ /* whitespace */ test ] export fn first() { assert(true); }
#[test]
async fn later() { time::sleep_until(3).await; assert(true); }''')
        listed = self.suite("--list")["cases"]
        self.assertEqual([(c["name"], c["line"], c["status"]) for c in listed],
                         [("first", 5, "listed"), ("later", 7, "listed")])
        self.assertEqual([c["name"] for c in self.suite("--filter", "later")["cases"]], ["later"])
        self.assertEqual(invoke("run", self.source).stdout, "ordinary main\n")
        bad = self.suite("--filter", "main", status=1)
        self.assertEqual((bad["cases"], bad["errors"][0]["code"]), ([], "E_TEST_NONE"))
        self.write("module lib; #[test] fn works() {}")
        self.assertEqual(invoke("check", self.source).returncode, 0)
        self.assertIn("E_NAME", invoke("run", self.source).stderr)
        self.assertIn(b"#[test]\nfn works()", self.fmt(self.source.read_bytes()).stdout)
        wrapped = b"module lib; #[\n test\n] fn works() {}"
        formatted = self.fmt(wrapped).stdout
        self.assertIn(b"#[\n    test\n]\nfn works()", formatted)
        self.assertEqual(self.fmt(formatted).stdout, formatted)
        self.write("module ordinary; fn helper() {}")
        self.assertIn("E_NAME", invoke("check", self.source).stderr)
        self.assertEqual(self.suite("--list")["cases"], [])
        self.assertEqual(self.suite(status=1)["errors"][0]["code"], "E_TEST_NONE")

    def test_unit_runner_compares_results_and_panics_continues_and_isolates_input(self):
        self.write('''module differential;
#[test] fn before() { let line = io::read_line(); assert(line == "once\\n"); }
#[test] fn broken() {
    io::println("PRIVATE-SENTINEL");
    assert(false);
}
#[test] fn value() -> i32 { -7 }
#[test] async fn after() -> i32 {
    time::sleep_until(2).await;
    let line = io::read_line(); assert(line == "once\\n"); 0
}''')
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"once\n")
        for engines in ("ast", "mir", "native", "both"):
            with self.subTest(engines=engines):
                report = self.suite("--engines=" + engines, "--input", fixture, status=1)
                self.assertEqual(report["errors"], [])
                self.assertEqual([(c["name"], c["status"]) for c in report["cases"]],
                                 [("before", "passed"), ("broken", "failed"), ("value", "failed"), ("after", "passed")])
                panic = report["cases"][1]["failure"]
                self.assertEqual((panic["line"], panic["column"], panic["code"]), (5, 5, "E_RUNTIME"))
                self.assertEqual(report["cases"][2]["failure"]["code"], "E_TEST_RESULT")
                self.assertNotIn("PRIVATE-SENTINEL", json.dumps(report))
        plain = invoke("test", "--input", fixture, self.source)
        self.assertIn("2 passed, 2 failed, 0 errors", plain.stdout)
        self.assertIn("assertion failed", plain.stderr)
        self.assertNotIn("PRIVATE-SENTINEL", plain.stdout + plain.stderr)

    def test_unit_runner_validates_modules_before_execution_and_scans_directories(self):
        for decl, code in (("#[test] fn t(x: i32) {}", "E_TYPE"), ("#[test] fn t() -> bool { true }", "E_TYPE"),
                           ("#[test] struct S {}", "E_SYNTAX"), ("#[test()] fn t() {}", "E_SYNTAX"),
                           ("#[other] fn t() {}", "E_SYNTAX"), ("#[test] #[test] fn t() {}", "E_SYNTAX"),
                           ("# [test] fn t() {}", "E_SYNTAX"), ("#/*gap*/[test] fn t() {}", "E_SYNTAX"),
                           ("fn broken() { absent; }", "E_NAME")):
            with self.subTest(decl=decl):
                self.write('module invalid; #[test] fn first() { io::println("early"); }\n' + decl)
                report = self.suite("--filter", "first", status=1)
                self.assertEqual((report["cases"], report["errors"][0]["code"]), ([], code))
        self.write("module a; #[test] fn one() {}")
        sub = self.source.parent / "tests"
        sub.mkdir()
        (sub / "more.sal").write_text("module b; #[test] fn two() {}")
        hidden = self.source.parent / ".salus-build"
        hidden.mkdir()
        (hidden / "unused.sal").write_text("not source")
        self.assertEqual([c["name"] for c in self.suite(target=self.source.parent)["cases"]], ["one", "two"])
        default = subprocess.run([str(BINARY), "test", "--list"], cwd=self.source.parent, capture_output=True, text=True)
        self.assertEqual((default.returncode, default.stdout.count("listed ")), (0, 2))
        missing = self.source.parent / "not here.sal"
        self.assertEqual(self.suite(target=missing, status=2)["errors"][0]["code"], "E_TEST_TOOL")
        for args in (["--engines==bad"], ["--filter"], ["--json", "--json"], ["--input", missing, self.source]):
            self.assertEqual(invoke("test", *args).returncode, 2)

    def test_unit_runner_detects_actual_native_divergence_without_revealing_data(self):
        self.write('module mixed;\n#[test] fn probe() { io::println("HIDDEN-ALPHA"); }\n'
                   '#[test] fn value() -> i32 { 0 }\n#[test] fn stops() { assert(false); }\n'
                   '#[test] fn audited() { trace::audit("HIDDEN-AUDIT"); }')
        # 실제 링커 경계에서 테스트마다 관찰 가능한 값 하나를 바꾼다. 두 인터프리터는 모두 원래 값을 유지한다.
        wrapper = self.source.parent / "linker with spaces"
        wrapper.write_text("#!" + sys.executable + "\nimport os, sys\nfrom pathlib import Path\n"
                           "p = next(Path(arg) for arg in sys.argv if arg.endswith('.ll'))\n"
                           "data = p.read_bytes(); assert b'HIDDEN-ALPHA' in data\n"
                           "data = data.replace(b'HIDDEN-ALPHA', b'HIDDEN-OMEGA').replace(b'HIDDEN-AUDIT', b'HIDDEN-OTHER')\n"
                           "data = data.replace(b'call void @salus_result_i32(i32 %result)', b'call void @salus_result_i32(i32 9)')\n"
                           "p.write_bytes(data.replace(b'i32 4, i32 22', b'i32 4, i32 23'))\n"
                           "os.execvp('clang++', ['clang++', *sys.argv[1:]])\n")
        wrapper.chmod(0o700)
        run = subprocess.run([str(BINARY), "test", "--json", "--engines=both", self.source],
                             env=dict(os.environ, SALUS_CLANGXX=str(wrapper)), text=True, capture_output=True, timeout=20)
        self.assertEqual((run.returncode, run.stderr), (1, ""), run)
        self.assertEqual([(c["name"], c["failure"]["code"]) for c in json.loads(run.stdout)["cases"]],
                         [(name, "E_TEST_DIFF") for name in ("probe", "value", "stops", "audited")])
        self.assertNotIn("HIDDEN-", run.stdout)

    @unittest.skipUnless(os.name == "posix", "native testing uses a POSIX child process")
    def test_unit_runner_handles_large_binary_streams_and_closed_parent_stdin(self):
        self.write("module binary; #[test] fn echo() { let value = io::read_line(); io::println(value); trace::audit(value); }")
        fixture = self.source.with_suffix(".input")
        fixture.write_bytes(b"chunk\x00" * 50000 + b"\n")
        run = subprocess.run([str(BINARY), "test", "--json", "--engines=both", "--input", fixture, self.source],
                             capture_output=True, preexec_fn=lambda: os.close(0), timeout=30)
        self.assertEqual((run.returncode, run.stderr), (0, b""), run)
        self.assertEqual(json.loads(run.stdout)["cases"][0]["status"], "passed")
        self.assertNotIn(b"chunk", run.stdout)

    def test_fmt_preserves_source_spelling_comments_and_grammar(self):
        source = ('\ufeffmodule x;import std.io;\r\n/// 문서 😀\r\n'
                  'fn main(){let a:Phi<str>=Phi::new("a  b"); // 뒤 😀\r\n'
                  'let q= /* outer /* nested */ 그대로 */ 3[[degR]/h];'
                  'let b=[1,2];let x=if(b[0]<b[1]){-b[0]}else{0};'
                  'io::println(f"{{문자}}  { b [ 0 ] + 1 }\r\n  둘");}').encode()
        expected = ('\ufeffmodule x;\r\nimport std.io;\r\n\r\n/// 문서 😀\r\nfn main() {\r\n'
                    '    let a: Phi<str> = Phi::new("a  b"); // 뒤 😀\r\n'
                    '    let q = /* outer /* nested */ 그대로 */ 3[[degR]/h];\r\n'
                    '    let b = [1, 2];\r\n    let x = if (b[0] < b[1]) {\r\n'
                    '        -b[0]\r\n    } else {\r\n        0\r\n    };\r\n'
                    '    io::println(f"{{문자}}  { b [ 0 ] + 1 }\r\n  둘");\r\n}\r\n').encode()
        result = self.fmt(source)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, expected, b""))
        self.assertEqual(self.fmt(expected).stdout, expected)
        for literal in (b'"a  \nb\\u{41}"', b'f"{{}}{ f"x" }"'):
            text = b'module m;fn main(){let s=' + literal + b';}'
            self.assertIn(literal, self.fmt(text).stdout)
        for ending in (b"\r", b"\r\r\n"):
            result = self.fmt(b"module x;\nfn main() {} // tail" + ending)
            self.assertEqual(self.fmt(result.stdout).stdout, result.stdout)

    def test_fmt_cli_check_tabs_invalid_input_and_editor_protocol(self):
        source = b'module x;fn lib(a:[i32;2])->i32{a[0]}'
        tabs = b'module x;\n\nfn lib(a: [i32; 2]) -> i32 {\n\ta[0]\n}\n'
        self.assertEqual(self.fmt(source, "--use-tabs").stdout, tabs)
        spaces = tabs.replace(b"\t", b"  ")
        self.assertEqual(self.fmt(source, "--indent-width", "2").stdout, spaces)
        self.assertEqual(json.loads(self.fmt(source, "--editor", "--use-tabs").stdout),
                         {"salusFormat": 1, "text": tabs.decode()})
        self.source.write_bytes(source)
        checked = invoke("fmt", "--check", self.source)
        self.assertEqual((checked.returncode, checked.stdout, checked.stderr), (1, "", ""))
        self.assertEqual(self.source.read_bytes(), source)
        self.assertEqual(self.fmt(tabs, "--check", "--use-tabs").returncode, 0)
        self.assertEqual(invoke("fmt", "--indent-width", "2", self.source).stdout.encode(), spaces)
        invalid = b'module x;fn broken(){let x="PRIVATE-SENTINEL'
        for opts in ([], ["--check"], ["--editor"]):
            result = self.fmt(invalid, *opts)
            self.assertEqual((result.returncode, result.stdout), (1, b""))
            self.assertIn(b"E_SYNTAX", result.stderr)
            self.assertNotIn(b"PRIVATE-SENTINEL", result.stderr)
        for opts in (["--indent-width", "0"], ["--indent-width", "17"], ["--indent-width", "x"],
                     ["--use-tabs", "--indent-width", "2"], ["--editor", "--check"], ["--other"]):
            self.assertEqual(self.fmt(source, *opts).returncode, 2)

    def test_fmt_preserves_execution_across_backends_and_adds_no_side_effects(self):
        data = (b'module live;struct N{val:i32;}fn twice(n:N)->i32 post(r:r>=0){n.val*2}'
                b'fn main(){let val:i32=7;let n=N{val};io::println(f"answer  { twice(n) }");}')
        self.source.write_bytes(data)
        formatted = self.fmt(data)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, b""))
        self.assertNotEqual(formatted.stdout, data)
        for content in (data, formatted.stdout):
            self.source.write_bytes(content)
            for engine in ("ast", "mir"):
                result = invoke("run", "--engine", engine, self.source)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "answer  14\n", ""))
            native = self.source.with_suffix("")
            self.assertEqual(invoke("build", "-o", native, self.source).returncode, 0)
            self.assertEqual(subprocess.check_output([str(native)]), b"answer  14\n")
        # 포매팅은 문법적으로 올바른 라이브러리를 받아들이며 그 본문은 결코 실행하지 않는다.
        broken = self.fmt(b'module x;fn unused(){assert(false);let n=unknown;}')
        self.assertEqual((broken.returncode, broken.stderr), (0, b""))

    def test_fmt_preserves_parser_boundaries_and_is_idempotent_for_repository_examples(self):
        compact = (b'module x; fn f(p:Channel<Channel<i32>>,q:Phi<str>)->bool {'
                   b' let a: [i32;2] = [1;2]; let b=1 . /* keep */ method();'
                   b' task::scope(async |s| { s.spawn(work()); }).await;'
                   b' (q as Phi<str>==q) }')
        out = self.fmt(compact)
        self.assertEqual((out.returncode, out.stderr), (0, b""))
        for token in (b'Channel<Channel<i32>>', b'[i32; 2] = [1; 2]', b'1 . /* keep */ method()',
                      b'async |s| {\n        s.spawn(work());\n    }).await;', b'Phi<str> == q'):
            self.assertIn(token, out.stdout)
        examples = [f.read_bytes() for f in sorted((ROOT / "examples").glob("*.sal"))]
        self.assertTrue(examples)
        for source in [out.stdout, *examples]:
            if source.startswith((b"// doc: requires ", b"// doc: roadmap(")):
                continue  # 설계 예제는 프로토타입 범위 밖의 언어 기능을 사용한다.
            first = self.fmt(source)
            self.assertEqual((first.returncode, first.stderr), (0, b""))
            self.assertEqual(self.fmt(first.stdout).stdout, first.stdout)

    def test_named_inspect_types_local_imports_without_foreign_navigation_ranges(self):
        root = self.source.parent
        library = root / "ward" / "rate.sal"
        library.parent.mkdir()
        library.write_text("module ward.rate; export struct Dose { export value: i32; } "
                           "export fn get() -> Dose { Dose { value: 7 } } fn foreign() {}\n")
        source = ("module app;\nimport ward.rate;\nstruct Dose { value: bool; }\n"
                  "fn work(d: rate:: Dose) {\n  let sample = rate::get();\n  let amount = sample.value;\n}\n"
                  "fn solo() { let stable = true; }\n")
        self.write(source)
        manifest = root / "program.salproj"
        manifest.write_text(f'entry "{self.source.name}";\n')

        def indexed(*args, stdin=None):
            result = subprocess.run([str(BINARY), "inspect", *map(str, args)], input=stdin, text=True,
                                    capture_output=True, cwd=root, timeout=4)
            self.assertEqual((result.returncode, result.stderr), (0, ""), result)
            return json.loads(result.stdout)

        linked = indexed(self.source)
        self.assertEqual(indexed(self.source.name), linked)
        self.assertEqual(indexed(manifest), linked)
        self.write("module saved; fn saved_only() {}\n")
        self.assertEqual(indexed("--stdin", self.source, stdin=source), linked)
        self.assertEqual(indexed("--stdin", "./" + self.source.name, stdin=source), linked)
        self.assertEqual(indexed("--project", manifest, "--stdin", root / "nested" / "open.sal", stdin=source), linked)
        self.assertEqual(indexed("--stdin", self.source, stdin=source + 'fn broken() { "'), linked)
        self.assertEqual(linked["version"], 1)
        self.assertEqual([symbol["name"] for symbol in linked["symbols"]],
                         ["Dose", "value", "work", "solo", "d", "sample", "amount", "stable"])
        self.assertEqual({symbol["name"]: symbol["detail"] for symbol in linked["symbols"]}["sample"], "let sample: ward.rate::Dose")
        self.assertIn("let amount: i32", [symbol["detail"] for symbol in linked["symbols"]])
        details = {item.get("detail"): item for item in linked["occurrences"]}
        for name in ("struct ward.rate::Dose", "rate::get -> ward.rate::Dose", "value: i32"):
            self.assertNotIn("symbol", details[name])
        self.assertEqual(details["struct ward.rate::Dose"]["range"]["start"], {"line": 3, "character": 18})

        anonymous = self.inspect(source)
        self.assertEqual(indexed("--stdin", self.source.name, stdin=source), anonymous)
        self.assertNotIn("let amount: i32", [symbol["detail"] for symbol in anonymous["symbols"]])
        independent_source = source.replace("work(d: rate:: Dose)", "work()")
        independent = self.inspect(independent_source)
        self.assertIn("let stable: bool", [symbol["detail"] for symbol in independent["symbols"]])
        for invalid in ("struct Broken { item: Nope; }", "export fn bad() -> Nope { 2 }"):
            library.write_text("module ward.rate; " + invalid + "\n")
            self.assertEqual(indexed("--stdin", self.source, stdin=independent_source), independent)
        library.unlink()
        self.assertEqual(indexed("--stdin", self.source, stdin=source), anonymous)
        if hasattr(os, "mkfifo"):
            os.mkfifo(library)
            self.assertEqual(indexed("--stdin", self.source, stdin=source), anonymous)

    def test_inspect_foreign_definitions_use_exact_utf16_identifier_ranges(self):
        library = self.source.parent / "ward" / "rate.sal"
        library.parent.mkdir()
        saved = ["module ward.rate; /* 😀 */ export fn get() -> Dose { Dose { value: 1, secret: 2 } }",
                 "export struct Dose { /* 😀 */ export value: i32; secret: i32; }",
                 "export enum Mode { Ready }", "export struct Open { export value: i32; }",
                 "fn hidden() {} struct Secret;"]
        disk = "\ufeff" + "\r".join(saved[:2]) + "\r\n" + "\r\n".join(saved[2:])
        library.write_bytes(disk.encode())
        lines = ["module current;", "import ward.rate;", "fn get() -> bool { true }",
                 "struct Dose { value: bool; }", "fn work(mode: rate::Mode) {", "  let local = get();",
                 "  let foreign = rate::get();", "  let amount = foreign.value;", "  let explicit = rate::Open { value: 3 };", "}",
                 "fn inaccessible(x: rate::Dose) { let wrong = x.secret; }", "fn hidden_call() { rate::hidden(); }",
                 "fn private_type() { let wrong: rate::Secret = false; }"]

        def indexed():
            result = subprocess.run([str(BINARY), "inspect", "--stdin", str(self.source)], input="\n".join(lines),
                                    capture_output=True, text=True, timeout=5)
            self.assertEqual((result.returncode, result.stderr), (0, ""), result.stderr)
            return json.loads(result.stdout)

        def at(index, line, name, content):
            offset = content.index(name)
            return [item for item in index["occurrences"] if item["range"]["start"] == {"line": line, "character": offset}]

        index = indexed()
        self.assertEqual(index["version"], 1)
        self.assertEqual(index["definitionSources"], {"1": {"path": "ward/rate.sal",
                         "sha256": hashlib.sha256("\n".join(saved).encode()).hexdigest()}})
        for use_line, token, decl_line, decl_token in [(4, "Mode", 2, "Mode"), (6, "get", 0, "get"),
                                                      (7, "value", 1, "value"), (8, "Open", 3, "Open"),
                                                      (8, "value", 3, "value"), (10, "Dose", 1, "Dose")]:
            [item] = at(index, use_line, token, lines[use_line])
            prefix = saved[decl_line][:saved[decl_line].index(decl_token)]
            start = len(prefix.encode("utf-16-le")) // 2
            self.assertNotIn("symbol", item)
            self.assertEqual(item["definition"], {"source": 1, "range": {
                "start": {"line": decl_line, "character": start},
                "end": {"line": decl_line, "character": start + len(decl_token)}}})
        [local] = at(index, 5, "get", lines[5])
        self.assertNotIn("definition", local)
        self.assertEqual(index["symbols"][local["symbol"]]["name"], "get")
        for line, token in [(10, "secret"), (11, "hidden"), (12, "Secret")]:
            self.assertFalse(any("definition" in item for item in at(index, line, token, lines[line])))
        library.write_bytes(disk.encode().replace("😀".encode(), b"\xff"))
        self.assertNotIn("definitionSources", indexed())

    def test_inspect_recovers_valid_declarations_without_executing(self):
        valid = "module nav; fn danger() { assert(false); } fn good(n: i32) -> i32 { let k = n + 1; k }"
        before = self.inspect(valid)
        self.assertEqual(self.inspect(valid + ' fn unfinished() { let s = "PRIVATE-SENTINEL'), before)
        broken = self.inspect(valid.replace("assert(false);", "unknown;"))
        self.assertIn("let k: i32", [s["detail"] for s in broken["symbols"]])
        self.assertEqual(self.inspect("module nav; fn unfinished(")["symbols"], [])
        self.assertEqual(self.inspect(valid + " @")["symbols"], before["symbols"])
        damaged = ('module nav; fn first() {} fn broken() { let x = ; '
                   '/* fn PRIVATE-SENTINEL() {} */ f"fn PRIVATE-SENTINEL() {{}} {5}"; } '
                   'export async fn recovered() { let count: i32 = 1; }')
        recovered = self.inspect(damaged)
        self.assertEqual([s["name"] for s in recovered["symbols"]], ["first", "recovered", "count"])
        self.assertEqual(recovered["symbols"][-1]["detail"], "let count: i32")

    def test_library_check_allows_missing_main_and_still_checks_all_bodies(self):
        self.write("module lib; fn helper() -> i32 { 1 }")
        self.assertEqual(invoke("check", self.source).returncode, 1)
        self.assertEqual(invoke("check", "--library", self.source).returncode, 0)
        self.assertEqual(invoke("run", self.source).returncode, 1)
        for body, code in (("fn helper() { unknown; }", "E_NAME"), ("fn main(n: i32) {}", "E_TYPE")):
            p = subprocess.run([str(BINARY), "check", "--library", "--stdin", "buffer.sal"],
                               input="module lib; " + body, text=True, capture_output=True)
            self.assertEqual((p.returncode, p.stdout), (1, ""))
            self.assertIn("buffer.sal:1:", p.stderr)
            self.assertIn(code, p.stderr)

    def test_documentation_omissions_require_a_library_check_of_the_stdin_source(self):
        source = '''module sample;
export fn length(n: i32 = 3) -> i32 pre(n > 0) post(r: r > 0) { ... }
fn checked() -> Result<u8> { ... }
fn main() { io::println(length()); let _ = checked(); }
'''
        self.write(source)
        result = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                input=source, capture_output=True, text=True, timeout=10)
        self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "", ""))
        executable = self.source.with_suffix(".bin")
        for args in (("check", "--library"), ("run",), ("run", "--engine", "mir"),
                     ("build", "-o", executable), ("emit-llvm",)):
            with self.subTest(args=args):
                result = invoke(*args, self.source)
                self.assertEqual((result.returncode, result.stdout), (1, ""))
                self.assertIn("[E_SYNTAX]", result.stderr)
        self.assertFalse(executable.exists())
        for args in (("check", "--library", "--doc-omissions"),
                     ("check", "--doc-omissions", "--stdin"), ("run", "--doc-omissions")):
            with self.subTest(args=args):
                invalid = invoke(*args, self.source)
                self.assertEqual((invalid.returncode, invalid.stdout), (2, ""))
        imported = self.source.with_name("imported.sal")
        imported.write_text("module imported; export fn length() -> i32 { ... }", encoding="utf-8")
        linked = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                input="module sample; import imported; fn checked() -> i32 { imported::length() }",
                                capture_output=True, text=True, timeout=10)
        self.assertEqual((linked.returncode, linked.stdout), (1, ""))
        self.assertIn("imported.sal:1:", linked.stderr)
        self.assertIn("[E_SYNTAX]", linked.stderr)

    def test_documentation_omissions_require_the_entire_function_body(self):
        for body, code in (
            ('fn f() -> str { "..." }', None),
            ("fn f() -> i32 { /* ... */\n ... // documented omitted body\n }", None),
            ('fn f() -> i32 { "..." }', "E_TYPE"),
            ("fn f() -> i32 { // ...\n }", "E_TYPE"),
            ("fn f() -> i32 { { ... } }", "E_TYPE"),
            ("fn f() -> i32 { ...; 4 }", "E_SYNTAX"),
            ("fn f() -> i32 { .. . }", "E_SYNTAX"),
        ):
            with self.subTest(body=body):
                result = subprocess.run([BINARY, "check", "--library", "--doc-omissions",
                                         "--max-errors", "4", "--stdin", self.source],
                                        input="module sample;\n" + body, capture_output=True, text=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1 if code else 0, ""), result)
                if code:
                    self.assertIn(f"[{code}]", result.stderr)
                else:
                    self.assertEqual(result.stderr, "")

    def test_documentation_struct_omissions_respect_imports_and_execution_boundaries(self):
        imported = self.source.with_name("known.sal")
        imported.write_text("module known; export struct Sample { export count: i32; private: i32; }", encoding="utf-8")
        source = "module sample; import known as model; struct Sample { ... }\n"
        for body, code in (("fn f(x: model::Sample) -> i32 { x.absent }", "E_NAME"),
                           ("fn f(x: model::Sample) -> i32 { x.private }", "E_MODULE_PRIVATE"),
                           ("fn f(x: model::Sample) -> bool { x.count }", "E_TYPE"),
                           ("fn f(x: Sample) -> i32 { x.count }", "E_DOC_FRAGMENT")):
            with self.subTest(body=body):
                result = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                        input=source + body, capture_output=True, text=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                self.assertIn(f"[{code}]", result.stderr)
        self.write(source + "fn main() {}")
        executable = self.source.with_suffix(".bin")
        for args in (("check", "--library"), ("run",), ("run", "--engine", "mir"), ("build", "-o", executable)):
            with self.subTest(args=args):
                result = invoke(*args, self.source)
                self.assertEqual((result.returncode, result.stdout), (1, ""))
                self.assertIn("[E_SYNTAX]", result.stderr)
        self.assertFalse(executable.exists())
        imported.write_text("module known; export struct Sample { ... }", encoding="utf-8")
        linked = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                input="module sample; import known; fn checked(x: known::Sample) {}",
                                capture_output=True, text=True, timeout=10)
        self.assertEqual((linked.returncode, linked.stdout), (1, ""))
        self.assertIn("known.sal:1:", linked.stderr)
        self.assertIn("[E_SYNTAX]", linked.stderr)

    def test_documentation_struct_omissions_check_the_effects_of_the_shown_layout(self):
        body = "fn inspect(value: Sample) -> bool { true }\nfn caller() { assert(inspect(Sample {})); }"
        for structure, code in (("struct Sample { ... }", None), ("struct Sample {}", None),
                                ("struct Sample { ~Sample() { io::println(3); } }", "E_TYPE")):
            with self.subTest(structure=structure):
                result = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                        input=f"module sample;\n{structure}\n{body}", capture_output=True,
                                        text=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1 if code else 0, ""), result)
                if code:
                    self.assertIn(f"[{code}]", result.stderr)
                    self.assertIn("can write output", result.stderr)
                else:
                    self.assertEqual(result.stderr, "")

    def test_documentation_control_omissions_preserve_the_surrounding_checks(self):
        cases = (
            ("fn f(b: bool) { if b { ... } else if b { ... } else { ... } }", None, ""),
            ("struct Flag { ready: bool; } fn f(base: Flag) { if (Flag { ..base }).ready { ... } }", None, ""),
            ("struct Flag { ready: bool; } fn f(base: Flag) { if Flag { ..base }.ready { ... } }",
             "E_SYNTAX", "wrap it in parentheses"),
            ("fn f(b: bool) { while b { /* brief */ ... } while let true = b { ... } }", None, ""),
            ("fn f() { for n in 0..3 { ... } for n in [1, 2] { ... } }", None, ""),
            ("fn f() { loop { ... } }", None, ""),
            ("fn f(b: bool) { if let flag = b { ... } else { ... } }", None, ""),
            ("fn f(b: bool) { match b { true => { ... }, false => { ... } } }", None, ""),
            ("fn f() -> i32 { { ... }; 3 }", None, ""),
            ('fn f() -> str { if true { "..." } else { "{ ... }" } }', None, ""),
            ("async fn f() { task::scope(async |s| { ... }).await; }", None, ""),
            ("async fn f() { let done = task::timeout_at(3, async |s| { ... }).await; }", None, ""),
            ("fn f() { if 1 { ... } }", "E_TYPE", "condition"),
            ("fn f() { while 1 { ... } }", "E_TYPE", "condition"),
            ("fn f() { for n in false { ... } }", "E_TYPE", "expects a fixed array"),
            ("fn f() { for n in false..1 { ... } }", "E_TYPE", "range"),
            ("fn f() { for true in [false] { ... } }", "E_MATCH", "refutable"),
            ("fn f() { for n in 0..3 { ... } io::println(n); }", "E_NAME", "unknown name `n`"),
            ("fn f(b: bool) { if let flag = b { ... } else { io::println(flag); } }", "E_NAME", "unknown name `flag`"),
            ("fn f(b: bool) { match b { true => { ... } } }", "E_MATCH", "false"),
            ("fn f(b: bool) -> i32 { if b { 4 } else { ... } }", "E_TYPE", "`else` branch"),
            ("fn f(b: bool) { let true = b else { ... }; }", "E_MATCH", "must exit"),
            ("fn f() { if true { { ... }; unknown; } }", "E_NAME", "unknown name `unknown`"),
            ("fn f() { if true { /* ... */ false } }", "E_TYPE", "`if` without `else`"),
            ("fn noisy() -> bool { io::println(4); true }\nfn f() { assert({ if noisy() { ... } true }); }",
             "E_TYPE", "can write output"),
        )
        for program, code, message in cases:
            with self.subTest(program=program):
                result = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                        input="module sample;\n" + program, capture_output=True, text=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1 if code else 0, ""), result)
                if code:
                    self.assertIn(f"[{code}]", result.stderr)
                    self.assertIn(message, result.stderr)
                else:
                    self.assertEqual(result.stderr, "")

    def test_documentation_control_omissions_require_a_complete_block_in_the_document(self):
        for program in (
            "fn f() { if true { ...; io::println(4); } }",
            "fn f() { while true { .. . } }",
            "fn f(b: bool) { if b { ...; io::println(4); } }",
            "fn f() { match true { ... } }",
            "fn f() { loop { ...; io::println(4); } }",
            "struct Guard { ~Guard() { ... } }",
            "fn f() { let action = move |n: i32| { ... }; }",
        ):
            with self.subTest(program=program):
                result = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                        input="module sample;\n" + program, capture_output=True, text=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                self.assertIn("[E_SYNTAX]", result.stderr)
        self.write("module sample; fn main() { let b = true; if b { ... } }")
        executable = self.source.with_suffix(".bin")
        for args in (("check", "--library"), ("run",), ("run", "--engine", "mir"),
                     ("build", "-o", executable)):
            with self.subTest(args=args):
                result = invoke(*args, self.source)
                self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                self.assertIn("[E_SYNTAX]", result.stderr)
                self.assertNotIn("wrap it in parentheses", result.stderr)
        self.assertFalse(executable.exists())
        self.source.with_name("helper.sal").write_text("module helper; export fn f() { while false { ... } }", encoding="utf-8")
        linked = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                input="module sample; import helper; fn f() { helper::f(); }",
                                capture_output=True, text=True, timeout=10)
        self.assertEqual((linked.returncode, linked.stdout), (1, ""), linked)
        self.assertIn("helper.sal:1:", linked.stderr)
        self.assertIn("[E_SYNTAX]", linked.stderr)

    def test_documentation_omissions_require_known_effects_in_restricted_calls(self):
        source = '''module sample;
fn opaque() -> bool { ... }
fn check_indirect() -> bool { opaque() }
fn opaque_job() -> i32 { ... }
fn job() -> i32 { opaque_job() }
'''
        cases = (
            ("fn caller() { assert(opaque()); }", "opaque"),
            ("fn caller() pre(check_indirect()) {}", "check_indirect"),
            ("async fn caller() { task::scope(async |scope| { scope.spawn_parallel(job()); }).await; }", "job"),
        )
        for caller, callee in cases:
            with self.subTest(caller=caller):
                result = subprocess.run([BINARY, "check", "--library", "--doc-omissions", "--stdin", self.source],
                                        input=source + caller, capture_output=True, text=True, timeout=10)
                self.assertEqual((result.returncode, result.stdout), (1, ""), result)
                self.assertRegex(result.stderr, r":6:\d+: \[E_TYPE\]")
                self.assertIn(f"calls `{callee}`, whose effects cannot be verified", result.stderr)

    def test_associated_functions_move_values_and_follow_the_nominal_type_in_every_engine(self):
        self.source.with_name("volume.sal").write_text('''module volume;
export struct Volume {
    export id: i32;
    export fn sample(id: i32) -> Volume { Volume { id: id } }
    ~Volume() { io::println(self.id); }
}
export struct RenderJob {
    volume: Volume;
    fn wrap(volume: Volume) -> RenderJob { RenderJob { volume: volume } }
    export fn new(volume: Volume) -> RenderJob { RenderJob::wrap(volume) }
    export fn read(job: RenderJob) -> i32 { job.volume.id }
}
''', encoding="utf-8")
        self.source.with_name("bridge.sal").write_text('''module bridge;
export import volume.{RenderJob as Job};
''', encoding="utf-8")
        self.write('''module sample;
import volume as original;
import volume.*;
import bridge.{Job as Selected};
struct RenderJobFactory { fn new() -> i32 { 11 } }
fn work() -> i32 {
    let volume = original::Volume::sample(id: 7);
    let job = Selected::new(volume);
    RenderJob::read(job)
}
fn main() { let n = work(); io::println(n + RenderJobFactory::new()); }
''')
        self.assert_engines((0, "7\n18\n", ""))
        formatted = invoke("fmt", self.source.with_name("volume.sal"))
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.source.with_name("volume.sal").write_text(formatted.stdout, encoding="utf-8")
        self.assertEqual(invoke("fmt", "--check", self.source.with_name("volume.sal")).returncode, 0)
        self.assert_engines((0, "7\n18\n", ""))

    @unittest.skipUnless(sys.platform in ("darwin", "linux"), "native REPL dynamic loading")
    def test_associated_function_navigation_and_breakpoints_use_the_resolved_member(self):
        library = self.source.with_name("helper.sal")
        library.write_text('''module helper;
export struct Stats {
    export fn get() -> i32 { 7 }
}
''', encoding="utf-8")
        self.write('''module sample;
import helper as lib;
import helper.{Stats as Selected};
struct Local { fn get() -> i32 { 4 } }
fn show() -> i32 { Selected::get() + Local::get() }
''')
        result = invoke("inspect", self.source)
        self.assertEqual(result.returncode, 0, result.stderr)
        report = json.loads(result.stdout)
        symbols = report["symbols"]
        member = next(index for index, symbol in enumerate(symbols) if symbol["name"] == "get")
        self.assertEqual(symbols[symbols[member]["parent"]]["name"], "Local")
        calls = [item for item in report["occurrences"] if item.get("symbol") == member and not item.get("declaration")]
        self.assertEqual([item["range"]["start"] for item in calls], [{"line": 4, "character": 44}])
        with self.live_native_repl(self.source) as (child, console, _, _):
            self.native_pause(child, ":break lib::Stats::get\nshow()\n", "helper::Stats::get", 2)
            library.write_text(library.read_text().replace("{ 7 }", "{ 9 }"), encoding="utf-8")
            self.native_repl_diagnostic(child, ":reload\n", b"Native module reloaded.")
            self.native_repl_diagnostic(child, ":clear Selected::get\n", b"Native breakpoint cleared: helper::Stats::get.")
            console(":continue\n", "13")
            console("show()\n", "13")
            out, err = child.communicate(timeout=12)
        self.assertEqual((child.returncode, out, err), (0, b"", b""))

    def test_inspect_associated_function_reexports_point_to_the_visible_type_binding(self):
        self.source.with_name("helper.sal").write_text('''module helper;
export struct Stats { export fn get() -> i32 { 7 } }
''', encoding="utf-8")
        self.source.with_name("bridge.sal").write_text('''module bridge;
export import helper.{Stats as PublicStats};
''', encoding="utf-8")
        for imports, call in (
            ("import bridge as b;", "b::PublicStats::get"),
            ("import bridge.{PublicStats as Picked};", "Picked::get"),
            ("import bridge.*;", "PublicStats::get"),
        ):
            with self.subTest(call=call):
                self.write(f"module sample;\n{imports}\nfn show() -> i32 {{ {call}() }}\n")
                result = invoke("inspect", self.source)
                self.assertEqual(result.returncode, 0, result.stderr)
                report = json.loads(result.stdout)
                member = next(item for item in report["occurrences"] if item.get("detail") == f"{call} -> i32")
                definition = member["definition"]
                self.assertEqual(report["definitionSources"][str(definition["source"])]["path"], "bridge.sal")
                self.assertEqual(definition["range"], {"start": {"line": 1, "character": 31},
                                                       "end": {"line": 1, "character": 42}})

    def test_fn_method_runs_inline_arc_callback_twice_with_independent_owned_futures(self):
        self.write('''module proof;
struct Payload {
    name: str;
    ~Payload() { trace::audit(self.name); }
    async fn read(&self, n: i32) -> i32 { time::sleep_until(1).await; n + 1 }
}
struct Message {
    tag: str;
    number: i32;
    ~Message() { trace::audit(self.tag); }
}
fn handler(msg: Message) -> i32 { 0 }
struct Runner {
    fn repeat<F: Fn>(&self, handler: F) -> Result<_> {
        let first = handler(Message { tag: "first", number: 8 });
        let second = handler(Message { tag: "second", number: 16 });
        Ok((first, second))
    }
}
async fn main() -> Result<void> {
    let state = Arc::new(Payload { name: "sender" });
    let runner = Runner {};
    let (first, second) = runner.repeat(move |msg: Message| {
        let state = state.clone();
        async move { state.read(msg.number).await }
    })?;
    io::println(second.await);
    io::println(first.await);
    Ok(())
}
''')
        self.assert_engines((0, "17\n9\n", "audit:second\naudit:first\naudit:sender\n"))
        text = self.source.read_text(encoding="utf-8")
        report = self.inspect(text)
        method = next(i for i, symbol in enumerate(report["symbols"]) if symbol["name"] == "repeat")
        parameter = next(i for i, symbol in enumerate(report["symbols"]) if symbol["name"] == "handler"
                         and symbol.get("detail") == "handler: F")
        self.assertEqual(sum(occurrence.get("symbol") == method for occurrence in report["occurrences"]), 2)
        self.assertEqual(sum(occurrence.get("symbol") == parameter for occurrence in report["occurrences"]), 3)
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.assertIn("fn repeat<F: Fn>(", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)

    def test_fn_methods_forward_named_callbacks_and_reuse_their_cell_environment(self):
        self.modules({"lib/runner.sal": '''module lib.runner;
export struct Runner {
    export fn invoke<F: Fn>(&self, n: i32, callback: F) -> i32 { callback(n) }
    export fn twice<F: Fn>(&self, callback: F) -> i32 {
        self.invoke(callback: callback, n: 2) + self.invoke(3, callback)
    }
}
'''})
        source = '''module proof;
import lib.runner.Runner;
fn exercise() -> i32 {
    let count = Cell::new(1);
    let runner = Runner {};
    let next = move |n: i32| { count.set(count.get() + n); count.get() };
    let first = runner.twice(next);
    let second = { let next = |n: i32| n * 10; runner.invoke(1, next) };
    first * 100 + second * 10 + runner.invoke(1, next)
}
'''
        self.write(source + "fn main() { io::println(exercise()); }\n")
        self.assert_engines((0, "1007\n", ""))
        self.write('''module proof;
struct Runner {
    fn twice<F: Fn>(&self, callback: F) -> i32 { callback(2) + callback(3) }
}
fn exercise() -> i32 {
    let increment = true;
    let next = move |n: i32| { if increment { n + 1 } else { n } };
    Runner {}.twice(next)
}
''')
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for flags in modes:
            with self.subTest(flags=flags):
                repl = self.repl("exercise()\n:quit\n", *flags, self.source)
                self.assertEqual((repl.returncode, repl.stdout, repl.stderr), (0, "7\n", ""))
        self.write("module proof; fn main() -> i32 { let identity = |value: bool| value; 7 }\n")
        standalone = invoke("emit-llvm", "--no-salus-runtime", self.source)
        self.assertEqual((standalone.returncode, standalone.stderr), (0, ""))
        self.assertNotIn("salus_owned_new", standalone.stdout)

    def test_arc_move_closure_can_supply_owned_futures_and_cancel_temporary_borrows(self):
        source = '''module shared;
struct Payload {
    id: i32;
    label: str;
    ~Payload() { trace::audit(self.label); }
    async fn read(&self, tick: i32) -> i32 {
        time::sleep_until(tick).await;
        self.id
    }
}
fn arc(id: i32, label: str) -> Arc<Payload> { Arc::new(Payload { id, label }) }
async fn main() {
    let owner = arc(31, "shared");
    let handler = move |delay: i32| {
        let owner = owner.clone();
        async move { owner.read(delay).await + 1 }
    };
    let first = handler(1);
    let second = handler(2);
    let _ = first;
    io::println(second.await);
    let cancelled = task::timeout_at(3, async |scope| {
        let temp = arc(21, "cancelled").read(9).await;
        io::println(temp);
    }).await;
    io::println(cancelled);
    io::println(handler(4).await);
}
'''
        self.write(source)
        self.assert_engines((0, "32\nfalse\n32\n", "audit:cancelled\naudit:shared\n"))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.assertIn("-> Arc<Payload>", formatted.stdout)
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", "--check", self.source).returncode, 0)
        navigation = self.inspect(source)
        target = next(i for i, symbol in enumerate(navigation["symbols"]) if symbol["name"] == "read")
        self.assertGreaterEqual(sum(o.get("symbol") == target for o in navigation["occurrences"]), 3)

    def test_arc_panic_unwinds_only_the_final_handle_and_preserves_runtime_repl(self):
        prefix = '''module shared;
struct Held { label: str; ~Held() { trace::audit(self.label); }
    fn tag(&self) -> i32 { 9 }
    fn fail(&self, divisor: i32) -> i32 { 12 / divisor }
}
fn test() -> i32 { Arc::<Held>::new(Held { label: "ephemeral" }).clone().tag() }
'''
        self.write(prefix + '''fn main() {
    let outer = Held { label: "outer" };
    let owner = Arc::new(Held { label: "once" });
    let another = owner.clone();
    let dead = another.fail(0);
}
''')
        self.assert_engines((1, "", "audit:once\naudit:outer\n" +
                             f"{self.source}:4:46: [E_RUNTIME] i32 division by zero\n"))
        self.write(prefix)
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for args in modes:
            with self.subTest(args=args):
                repl = self.repl("test()\n:quit\n", *args, self.source)
                self.assertEqual((repl.returncode, repl.stdout, repl.stderr), (0, "9\n", "audit:<masked>\n"))

    def test_generic_structs_specialize_owned_fields_and_preserve_phantom_identity(self):
        self.modules({
            "lib/box.sal": '''module lib.box;
export struct Box<T> { export value: T; }
export struct State<T>;
export struct Public;
export struct Scoped<T> { export input: T; export stamp: Public; }
export fn echo(t: Box<String>) -> Result<Box<String>> { Ok(t) }
export fn read(t: &Box<i32>) -> i32 { t.value }
''',
            "lib/bridge.sal": "module lib.bridge; export import lib.box.{Box as Crate, State, Public};\n",
            "lib/other.sal": "module lib.other; export struct Public; export struct State<T>;\n",
        })
        self.write('''module proof;
import lib.box;
import lib.bridge.{Crate, State, Public as Stamp};
import lib.other;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
struct Held { owned: Crate<Guard>; }
fn demo() -> Result<void> {
    let value: Crate<i32> = box::Box::<i32> { value: 19 };
    io::println(box::read(&value));
    let owned = box::echo(Crate::<String> { value: "owned" })?;
    io::println(owned.value);
    let both = Held { owned: Crate::<Guard> { value: Guard { label: "first" } } };
    let nested: Crate<Crate<i32>> = Crate::<Crate<i32>> { value: Crate::<i32> { value: 7 } };
    let updated = Crate::<Crate<i32>> { ..nested };
    io::println(updated.value.value);
    let same: box::State<Stamp> = State::<box::Public> {};
    let different: State<other::Public> = State::<other::Public> {};
    let other_decl: other::State<Stamp> = other::State::<Stamp> {};
    let typed: box::Scoped<other::Public> = box::Scoped::<other::Public> {
        input: other::Public {}, stamp: Stamp {},
    };
    let vector = Vec::<Crate<Guard>>::new();
    let panic_cleanup = Crate::<Guard> { value: Guard { label: "last" } };
    Ok(())
}
fn main() -> Result<void> { demo() }
''')
        self.assert_engines((0, "19\nowned\n7\n", "audit:last\naudit:first\n"))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", self.source).stdout, formatted.stdout)
        self.assert_engines((0, "19\nowned\n7\n", "audit:last\naudit:first\n"))
        inspected = invoke("inspect", self.source)
        self.assertEqual((inspected.returncode, inspected.stderr), (0, ""))
        self.assertIn("lib.box::Box<i32>", inspected.stdout)

    def test_generic_structs_repeat_a_layout_failure_without_a_stale_cycle(self):
        rows = ["module proof;", "struct Deep<T> { item: T; }", "struct Level0;"]
        rows.extend(f"struct Level{i} {{ item: Level{i - 1}; }}" for i in range(1, 256))
        rows.extend(f"fn {name}() {{ let invalid: Deep<Level255> = Deep::<Level255> {{}}; }}"
                    for name in ("first", "second"))
        rows.append("fn main() { let valid = Deep::<i32> { item: 7 }; }")
        self.write("\n".join(rows) + "\n")
        result = invoke("check", "--max-errors", "8", self.source)
        self.assertEqual((result.returncode, result.stdout), (1, ""), result)
        self.assertEqual(result.stderr.count("[E_TYPE] struct fields are nested too deeply"), 2, result.stderr)
        self.assertNotIn("recursive", result.stderr)

    def test_generic_structs_keep_repl_nominal_arguments_and_loaded_wrappers(self):
        self.write('''module proof;
struct Box<T> { value:T; }
struct State<T>;
fn view(n: &Box<i32>) -> i32 { n.value }
fn demo(n: i32) -> i32 { let value = Box::<i32> { value: n }; view(&value) }
fn main() {}
''')
        prompt = "demo(5)\n{ let t = Box::<i32> { value: 7 }; view(&t) }\n:quit\n"
        engines = [()]
        if sys.platform in ("darwin", "linux"):
            engines.append(("--engine", "native"))
        for args in engines:
            with self.subTest(args=args):
                result = self.repl(prompt, *args, self.source)
                self.assertEqual((result.returncode, result.stdout, result.stderr), (0, "5\n7\n", ""))
        local = ("let left = { struct Key; State::<Key> {} };\n"
                 "let peer = { struct Key; State::<Key> {} };\n"
                 "let joined = if true { left } else { peer };\n:quit\n")
        result = self.repl(local, self.source)
        self.assertEqual(result.returncode, 0, result)
        self.assertIn("left : State<", result.stdout)
        self.assertIn("peer : State<", result.stdout)
        self.assertIn("[E_TYPE]", result.stderr)

    def test_generic_struct_receiver_methods_inherit_the_actual_type_and_ownership(self):
        self.modules({
            "lib/slot.sal": '''module lib.slot;
fn helper(value: i32) -> i32 { value + 1 }
export struct Slot<T> {
    export data: T;
    export count: i32;
    export fn carry(&self, value: T) -> Result<T> {
        fn local(data: T) -> T { data }
        Ok(local(value))
    }
    export fn total(&self, delta: i32 = helper(2)) -> i32 pre(delta >= 0) { self.count + delta }
    export fn change(&mut self, data: T) { self.data = data; self.count = self.total(1); }
    export fn take(self) -> T { self.data }
    fn private(&self) -> i32 { self.count }
}
''',
            "lib/relay.sal": "module lib.relay; export import lib.slot.{Slot as Alias};\n",
        })
        self.write('''module proof;
import lib.relay.{Alias};
import lib.slot;
struct Guard { label: str; ~Guard() { trace::audit(self.label); } }
fn default_total(n: i32 = Alias::<i32> { data: 1, count: 4 }.total()) -> i32 { n }
fn demo() -> Result<void> {
    let n = Alias::<i32>{ data: 5, count: 1 };
    io::println(n.carry(8)?);
    io::println(n.take());
    let text = Alias::<String>{ data: "old", count: 2 };
    io::println(text.carry(String::from("new"))?);
    io::println(text.take());
    var guard = Alias::<Guard>{ data: Guard { label: "displaced" }, count: 3 };
    guard.change(Guard { label: "retained" });
    io::println(guard.total());
    let kept = guard.take();
    io::println(default_total());
    Ok(())
}
fn main() -> Result<void> { demo() }
''')
        self.assert_engines((0, "8\n5\nnew\nold\n7\n7\n", "audit:displaced\naudit:retained\n"))
        formatted = invoke("fmt", self.source)
        self.assertEqual((formatted.returncode, formatted.stderr), (0, ""))
        self.write(formatted.stdout)
        self.assertEqual(invoke("fmt", self.source).stdout, formatted.stdout)
        inspected = invoke("inspect", self.source)
        self.assertEqual((inspected.returncode, inspected.stderr), (0, ""))
        methods = [item for item in json.loads(inspected.stdout)["occurrences"]
                   if item.get("detail") in ("carry -> Result<String>", "carry -> Result<i32>")]
        self.assertEqual(len(methods), 2)
        self.assertEqual(methods[0]["definition"], methods[1]["definition"])
        self.write('''module proof;
struct Slot<T> { count: i32; fn total(&self) -> i32 { self.count + 3 } }
fn default_total(n: i32 = Slot::<i32> { count: 4 }.total()) -> i32 { n }
''')
        modes = [()]
        if sys.platform in ("darwin", "linux"):
            modes.append(("--engine", "native"))
        for args in modes:
            with self.subTest(args=args):
                console = self.repl("default_total()\n:quit\n", *args, self.source)
                self.assertEqual((console.returncode, console.stdout, console.stderr), (0, "7\n", ""))


if __name__ == "__main__":
    run_cli_unittest(globals())
