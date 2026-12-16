"""실제 Salus 컴파일러로 문서 예제를 검사하고 진단을 원문 위치에 대응시킨다."""

from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import re
import subprocess

from design_examples import coordinates, snippet_layout
from design_lexer import Problem
from design_syntax import DesignGrammar, Source
from scan import issue


MAX_ERRORS = 64
DIAGNOSTIC = re.compile(r"^(.*):(\d+):(\d+): \[(E_[A-Z0-9_]+)\] (.*)$")
IDENTIFIER = re.compile(r"[A-Za-z_][A-Za-z_0-9]*")


def relative(root, path):
    try:
        return path.relative_to(root).as_posix()
    except ValueError:
        return path.as_posix()


def run(salus, root, args, source=None):
    return subprocess.run([salus, *args], cwd=root, input=source, capture_output=True,
                          check=False, timeout=30)


def project_manifests(salus, root):
    projects = []
    for manifest in sorted((root / "examples").rglob("*.salproj")):
        result = run(salus, root, ("project", relative(root, manifest)))
        if result.returncode or result.stderr:
            raise RuntimeError(f"could not read {relative(root, manifest)}: "
                               f"{result.stderr.decode('utf-8').strip()}")
        info = json.loads(result.stdout)
        projects.append((manifest, Path(info["entry"]).resolve(), Path(info["checks"]).resolve()))
    return projects


def project_for(path, projects):
    # 소스 경로가 직접 일치하는 경우를 checks 디렉터리 안에 있는 경우보다 먼저 선택한다.
    exact = [manifest for manifest, entry, checks in projects if path in (entry, checks)]
    if exact:
        choices = exact
    else:
        containing = [(len(checks.parts), manifest) for manifest, _, checks in projects
                      if checks.is_dir() and checks in path.parents]
        longest = max((depth for depth, _ in containing), default=0)
        choices = [manifest for depth, manifest in containing if depth == longest]
    if len(choices) > 1:
        raise RuntimeError(f"ambiguous project context for {path}")
    return choices[0] if choices else None


def documented_projects(root, projects):
    path = root / "tests/doc/prelude/projects.json"
    if not path.is_file():
        return {}
    data = json.loads(path.read_text(encoding="utf-8"))
    known = {relative(root, manifest): manifest for manifest, _, _ in projects}
    mappings = {}
    if not isinstance(data, dict):
        raise ValueError("tests/doc/prelude/projects.json must map documents to modules")
    for document, modules in data.items():
        if not document.endswith(".md") or not isinstance(modules, dict):
            raise ValueError(f"invalid document project mapping: {document}")
        for module, project in modules.items():
            if not isinstance(project, str) or project not in known:
                raise ValueError(f"unknown project for {document} module {module}: {project}")
            mappings[(document, module)] = known[project]
    return mappings


def documented_sections(root):
    path = root / "tests/doc/prelude/sections.json"
    if not path.is_file():
        return {}
    sections = {}

    def fixture_asset(asset, key):
        if not isinstance(asset, str):
            raise ValueError(f"invalid document fixture path for {key}: {asset}")
        resolved = (root / asset).resolve()
        if not resolved.is_relative_to(path.parent) or not resolved.is_file():
            raise ValueError(f"missing or out-of-scope document fixture for {key}: {asset}")

    def identifier(value):
        return isinstance(value, str) and IDENTIFIER.fullmatch(value)

    def selected_members(value):
        return (isinstance(value, list) and value and all(map(identifier, value))
                and len(set(value)) == len(value))

    data = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(data, list):
        raise ValueError("tests/doc/prelude/sections.json must list document fixtures")
    for section in data:
        if not isinstance(section, dict) or not isinstance(section.get("path"), str) or type(section.get("line")) is not int:
            raise ValueError(f"invalid document fixture location: {section}")
        key = (section["path"], section["line"])
        if key in sections:
            raise ValueError(f"duplicate document fixture: {key}")
        legacy = "module" in section or "source" in section
        if legacy or "project" in section:
            fixture_asset(section.get("project"), key)
        if legacy:
            fixture_asset(section.get("source"), key)
            if not section.get("module"):
                raise ValueError(f"missing document prelude module for {key}")
        names = set()
        if "doc_modules" in section:
            modules = section["doc_modules"]
            if not isinstance(modules, list) or not modules:
                raise ValueError(f"doc_modules must list external modules for {key}")
            for module in modules:
                if not isinstance(module, dict) or set(module) - {"module", "source", "public"}:
                    raise ValueError(f"invalid external module fixture for {key}: {module}")
                name = module.get("module")
                if (not isinstance(name, str) or not re.fullmatch(r"(?:med|std)(?:\.[A-Za-z_][A-Za-z_0-9]*)+", name)
                        or name == "med.geometry" or not isinstance(module.get("public", False), bool)):
                    raise ValueError(f"invalid external module name or visibility for {key}: {module}")
                if name in names or name == section.get("module"):
                    raise ValueError(f"duplicate external module fixture for {key}: {name}")
                names.add(name)
                fixture_asset(module.get("source"), key)
                if not module["source"].endswith(".sal"):
                    raise ValueError(f"an external module fixture must use a .sal source for {key}: {name}")
            for module in modules:
                if module.get("public", False) and module["module"].rsplit(".", 1)[0] not in names:
                    raise ValueError(f"a public external submodule needs its immediate parent for {key}: {module['module']}")
        elif not legacy:
            parameters = section.get("parameters")
            if (set(section) != {"path", "line", "snippet_sha256", "parameters"}
                    or not isinstance(parameters, str) or not parameters.strip()
                    or any(char in parameters for char in "\r\n;{}")):
                raise ValueError(f"missing or invalid parameter-only document fixture context for {key}")
        if "doc_imports" in section:
            imports = section["doc_imports"]
            if (legacy or "receiver" in section or any(field in section for field in ("import_prelude", "prelude_members"))
                    or not isinstance(imports, dict) or not imports
                    or any(module not in names or not selected_members(members) for module, members in imports.items())):
                raise ValueError(f"invalid document imports for {key}: {imports}")
        if "module_imports" in section:
            # 모듈 조각 원문이 가져오지 않고 한정자로만 쓰는 등록 모듈을 일반 import로 연결한다.
            imports = section["module_imports"]
            if (set(section) != {"path", "line", "snippet_sha256", "doc_modules", "module_imports"}
                    or not isinstance(imports, list) or not imports
                    or any(not isinstance(name, str) or name not in names for name in imports)
                    or len(set(imports)) != len(imports)):
                raise ValueError(f"invalid document module imports for {key}: {imports}")
        if "receiver" in section:
            receiver = section["receiver"]
            if (legacy or any(field in section for field in ("project", "parameters", "body_prelude",
                                                            "import_prelude", "prelude_members"))
                    or not isinstance(receiver, dict) or set(receiver) != {"name", "fields", "module", "members"}
                    or not identifier(receiver["name"])
                    or not isinstance(receiver["fields"], dict) or not receiver["fields"]
                    or any(not identifier(name) or not isinstance(value, str) or not value.strip()
                           or any(char in value for char in "\r\n;{}") for name, value in receiver["fields"].items())
                    or not isinstance(receiver["module"], str) or receiver["module"] not in names
                    or not selected_members(receiver["members"])):
                raise ValueError(f"invalid document receiver fixture for {key}: {receiver}")
        if "extend_structure" in section:
            extension = section["extend_structure"]
            if (set(section) != {"path", "line", "snippet_sha256", "doc_modules", "extend_structure"}
                    or not isinstance(extension, dict)
                    or set(extension) != {"name", "module", "members", "shared_void_methods"}
                    or not identifier(extension["name"])
                    or not isinstance(extension["module"], str) or extension["module"] not in names
                    or not selected_members(extension["members"])
                    or not selected_members(extension["shared_void_methods"])):
                raise ValueError(f"invalid document structure extension for {key}: {extension}")
        sections[key] = section
    return sections


def section_for(snippet, sections):
    section = sections.get((snippet.path, snippet.line)) if snippet.kind == "block" else None
    if section and sha256("\n".join(snippet.lines).encode("utf-8")).hexdigest() != section["snippet_sha256"]:
        raise ValueError(f"document fixture source has changed at {snippet.path}:{snippet.line}")
    return section


# 합성 코드에는 원문 위치를 배정하지 않는다. Markdown에서 꺼낸 꼬리 식의 텍스트는
# 그대로 두고 Result::Ok로 감싸 실제 성공 타입을 검사한다.
def compiler_pieces(layout, parameters="", prelude_import="", body_prelude="", receiver=None, doc_imports=None):
    if receiver is not None:
        *prefix, methods = layout.pieces
        members = ", ".join(receiver["members"])
        fields = "".join(f"    {name}: {kind};\n" for name, kind in receiver["fields"].items())
        return [*prefix, (f'import {receiver["module"]}.{{{members}}};\n', -1),
                (f'struct {receiver["name"]} {{\n{fields}', -1), methods, ("\n}", -1)]
    if layout.wrapper != "async-body":
        return layout.pieces
    *prefix, (body, offset) = layout.pieces
    if prelude_import:
        prefix.append((f"import {prelude_import};\n", -1))
    for module, members in (doc_imports or {}).items():
        prefix.append((f"import {module};\nimport {module}.{{{', '.join(members)}}};\n", -1))
    prefix.extend(layout.hoisted_items)
    result = "_" if layout.value_tail else "void"
    prefix.append((f"async fn __doc_example({parameters}) -> Result<{result}> {{\n", -1))
    if body_prelude:
        prefix.append((body_prelude + "\n", -1))
    if not layout.value_tail:
        return [*prefix, (body, offset), ("\n}", -1)]
    tail = layout.tail_offset
    return [*prefix, (body[:tail], offset), ("Result::Ok(", -1),
            (body[tail:], offset + tail), ("\n)\n}", -1)]


def extend_structure_pieces(grammar, layout, extension):
    *prefix, (body, offset) = layout.pieces
    if layout.wrapper != "module" or layout.hoisted_imports or offset != 0:
        raise ValueError("a document structure extension needs a standalone structure block")
    source = Source(grammar, body, doc=True)
    start = source.lexer.skip(0)
    if source.lexer.token(start).text == "export":
        start = source.lexer.skip(source.lexer.token(start).end)
    keyword = source.lexer.token(start)
    name = source.lexer.token(source.lexer.skip(keyword.end))
    if keyword.text != "struct" or name.text != extension["name"]:
        raise ValueError(f"document structure extension needs struct {extension['name']}")
    source.parse("struct_decl", start)
    closing = source.previous[len(body)] - 1
    if body[closing] != "}":
        raise ValueError("a document structure extension requires a structure body")
    members = ", ".join(extension["members"])
    selected = f'import {extension["module"]}.{{{members}}};\n'
    methods = "".join(f"    fn {name}(&self) -> void {{ ... }}\n" for name in extension["shared_void_methods"])
    return [*prefix, (selected, -1), (body[:closing], 0), ("\n" + methods, -1), (body[closing:], closing)]


# 컴파일러가 보고한 합성 소스 좌표를 조각의 원문 오프셋에 투영한다.
# 래퍼 안의 진단은 원문 기대 진단을 충족할 수 없다.
def mapped_position(snippet, pieces, line, column):
    text = "".join(part for part, _ in pieces)
    rows = text.split("\n")
    if not 1 <= line <= len(rows) or not 1 <= column <= len(rows[line - 1]) + 1:
        return None
    offset = sum(len(row) + 1 for row in rows[:line - 1]) + column - 1
    for part, start in pieces:
        if offset < len(part):
            return None if start < 0 else coordinates(snippet, start + offset)
        offset -= len(part)
    if offset == 0 and pieces and pieces[-1][1] >= 0:
        part, start = pieces[-1]
        return coordinates(snippet, start + len(part))
    return None  # 합성한 닫기 코드 내부에서 입력이 끝났다.


def read_diagnostics(root, snippet, pieces, stderr):
    diagnostics, other = [], []
    for text in stderr.splitlines():
        match = DIAGNOSTIC.fullmatch(text)
        if match is None:
            other.append(text)
            continue
        file, line, column, code, message = match.groups()
        path = (root / file).resolve()
        line, column = int(line), int(column)
        origin = "linked"
        if path == (root / snippet.path).resolve():
            origin = "source"
            if pieces is not None:
                mapped = mapped_position(snippet, pieces, line, column)
                if mapped is None:
                    origin = "wrapper"
                else:
                    line, column = mapped
        diagnostic = dict(path=relative(root, path), line=line, column=column, origin=origin,
                          code=code, message=message.replace(str(root) + "/", ""))
        diagnostics.append(diagnostic)
    return diagnostics, other


# 원문 행과 코드가 같은 진단 하나를 기대 표지 하나에만 배정한다.
# 표지가 모두 일치해도 래퍼·연결 파일을 포함하여 남은 진단이 있으면 수락하지 않는다.
def classify(returncode, stdout, diagnostics, other, expectations):
    observed, unmatched = [], list(range(len(diagnostics)))
    for expected in expectations:
        same_line = [i for i in unmatched if diagnostics[i]["origin"] == "source"
                     and diagnostics[i]["line"] == expected["line"]]
        match = next((i for i in same_line if diagnostics[i]["code"] == expected["code"]), None)
        if match is not None:
            unmatched.remove(match)
            state = "matched"
        else:
            state = "wrong-code" if same_line else "missing"
        observed.append(dict(expected, status=state))
    if other or stdout or returncode not in (0, 1) or bool(diagnostics) != (returncode == 1):
        state = "tool-error"
    elif not diagnostics:
        state = "diagnostic-mismatch" if expectations else "accepted"
    elif expectations and all(marker["status"] == "matched" for marker in observed) and not unmatched:
        state = "expected-errors"
    elif any(marker["status"] == "wrong-code" for marker in observed):
        state = "diagnostic-mismatch"
    else:
        state = "blocked"
    return state, observed, unmatched


def check_snippet(root, salus, snippet, marker, grammar, projects, contexts, section=None):
    item = {key: marker[key] for key in ("path", "line", "kind", "mode", "detail")}
    expectations = marker["expectations"]
    if marker["mode"] in ("roadmap", "fragment"):
        return dict(item, status="deferred", expectations=[dict(e, status="deferred") for e in expectations])

    path = root / snippet.path
    project = project_for(path, projects)
    if snippet.kind == "file":
        source = path.read_bytes()
        pieces = None
        item["wrapper"] = "file"
    else:
        try:
            layout = snippet_layout(grammar, snippet)
        except Problem as error:
            line, column = coordinates(snippet, error.offset)
            return dict(item, status="design-invalid",
                        preparation_error=dict(line=line, column=column, message=str(error)),
                        expectations=[dict(e, status="missing") for e in expectations])
        # 선언만 있는 모듈 블록의 doc_imports는 래퍼 함수 없이 모듈 머리 뒤에 import로만 붙는다(아래).
        doc_imports = section.get("doc_imports") if section else None
        module_doc_imports = doc_imports is not None and layout.wrapper == "module"
        wrapper_keys = ("module", "source", "parameters", "import_prelude", "prelude_members", "body_prelude",
                        *(() if module_doc_imports else ("doc_imports",)))
        wrapper_context = section and any(key in section for key in wrapper_keys)
        if wrapper_context and layout.wrapper != "async-body":
            raise ValueError(f"document fixture needs a statement body at {snippet.path}:{snippet.line}")
        prelude_import = section["module"] if section and section.get("import_prelude") else ""
        if section and section.get("prelude_members"):
            prelude_import = section["module"] + ".{" + ", ".join(section["prelude_members"]) + "}"
        receiver = section.get("receiver") if section else None
        extension = section.get("extend_structure") if section else None
        if receiver is not None and (layout.wrapper != "module" or layout.hoisted_imports
                                     or layout.pieces[-1] != ("\n".join(snippet.lines), 0)):
            raise ValueError(f"document fixture needs a standalone method block at {snippet.path}:{snippet.line}")
        pieces = compiler_pieces(layout, section.get("parameters", "") if section else "", prelude_import,
                                 section.get("body_prelude", "") if section else "", receiver, doc_imports)
        if extension is not None:
            if layout.pieces[-1] != ("\n".join(snippet.lines), 0):
                raise ValueError(f"document structure extension needs contiguous source at {snippet.path}:{snippet.line}")
            pieces = extend_structure_pieces(grammar, layout, extension)
            item["extend_structure"] = extension
            item["snippet_sha256"] = sha256(layout.pieces[-1][0].encode("utf-8")).hexdigest()
        module_imports = section.get("module_imports") if section else None
        if module_imports is not None and doc_imports is not None:
            # 섹션 검증도 이 조합을 거부한다. 함께 받으면 module_imports에 없는 모듈의 선택 import가 조용히 버려진다.
            raise ValueError(f"document module imports cannot be combined with doc_imports at {snippet.path}:{snippet.line}")
        if module_imports is not None or module_doc_imports:
            selected = doc_imports if module_doc_imports else {}
            names = module_imports if module_imports is not None else list(selected)
            label = "module imports" if module_imports is not None else "imports in a module block"
            if layout.wrapper != "module" or layout.hoisted_imports or layout.pieces[-1] != ("\n".join(snippet.lines), 0):
                raise ValueError(f"document {label} need a standalone module block at {snippet.path}:{snippet.line}")
            # 원문이 이미 가져오는 모듈은 합성하지 않는다. 겹치면 처리계가 원문의 import를 한정자 중복으로 보고한다.
            imported = [name for name in names
                        if re.search(rf"\bimport\s+{re.escape(name)}(?![A-Za-z_0-9])", layout.pieces[-1][0])]
            if imported:
                raise ValueError(f"document {label} repeat an original import at {snippet.path}:{snippet.line}: {imported}")
            *prefix, original = pieces
            # 선택 import는 doc_imports에만 있다. 합성 줄은 모두 wrapper 위치로 보고된다.
            lines = "".join(f"import {name};\n" + (f"import {name}.{{{', '.join(selected[name])}}};\n" if name in selected else "")
                            for name in names)
            pieces = [*prefix, (lines, -1), original]
            item["module_imports" if module_imports is not None else "doc_imports"] = (
                module_imports if module_imports is not None else doc_imports)
            item["snippet_sha256"] = sha256(original[0].encode("utf-8")).hexdigest()
        source = "".join(part for part, _ in pieces).encode("utf-8")
        wrapper = layout.wrapper
        if receiver is not None:
            wrapper = "struct-methods"
            item["snippet_sha256"] = sha256(layout.pieces[-1][0].encode("utf-8")).hexdigest()
        elif wrapper == "async-body":
            wrapper = "async-result-inferred" if layout.value_tail else "async-result-void"
        if section and "parameters" in section and not any(key in section for key in ("source", "doc_modules")):
            item["parameters"] = section["parameters"]
            item["snippet_sha256"] = sha256("\n".join(snippet.lines).encode("utf-8")).hexdigest()
        if doc_imports is not None:
            item["doc_imports"] = doc_imports
            item["snippet_sha256"] = sha256("\n".join(snippet.lines).encode("utf-8")).hexdigest()
        item.update(wrapper=wrapper, value_tail=layout.value_tail,
                    hoisted_imports=layout.hoisted_imports)
        if layout.module is not None:
            item["module"] = layout.module
            configured = contexts.get((snippet.path, layout.module))
            if configured:
                if project and configured != project:
                    raise RuntimeError(f"conflicting project contexts for {snippet.path} module {layout.module}")
                project = configured
    args = ["check", "--library", "--max-errors", str(MAX_ERRORS)]
    if snippet.kind == "block":
        args.append("--doc-omissions")
    if section:
        if "project" in section:
            if project:
                raise ValueError(f"conflicting project contexts for {snippet.path}:{snippet.line}")
            project = root / section["project"]
        if "source" in section:
            item["doc_prelude"] = section["source"]
            args.extend(("--doc-prelude", f'{section["module"]}={section["source"]}'))
        if "doc_modules" in section:
            item["doc_modules"] = section["doc_modules"]
            for module in section["doc_modules"]:
                args.extend(("--doc-module", f'{module["module"]}={module["source"]}'))
                if module.get("public", False):
                    args.extend(("--doc-public", module["module"]))
    if project is not None:
        item["project"] = relative(root, project)
        args.extend(("--project", item["project"]))
    result = run(salus, root, (*args, "--stdin", str(path)), source)
    stdout = result.stdout.decode("utf-8")
    diagnostics, other = read_diagnostics(root, snippet, pieces, result.stderr.decode("utf-8"))
    status, observed, unmatched = classify(result.returncode, stdout, diagnostics, other, expectations)
    if snippet.kind == "block" and any(d["code"] == "E_DOC_FRAGMENT" and d["origin"] == "source" for d in diagnostics):
        item["fragment_required"] = True
        if status == "expected-errors":
            status = "blocked"
    item.update(status=status, source_sha256=sha256(source).hexdigest(), check_exit=result.returncode,
                diagnostics=diagnostics, expectations=observed, unexpected_diagnostics=unmatched)
    if stdout or other:
        item.update(stdout=stdout, other_stderr=other)
    return item


def check(root, salus, snippets, marker_items):
    try:
        projects = project_manifests(salus, root)
        contexts = documented_projects(root, projects)
        sections = documented_sections(root)
        grammar = DesignGrammar((root / "spec/grammar.ebnf").read_text(encoding="utf-8"))
        by_location = {(marker["path"], marker["line"], marker["kind"]): marker for marker in marker_items}
        items = sorted((check_snippet(root, salus, snippet,
                                     by_location[(snippet.path, snippet.line, snippet.kind)], grammar, projects, contexts,
                                     section_for(snippet, sections))
                        for snippet in snippets),
                       key=lambda item: (item["path"], item["line"], item["kind"]))
        seen = Counter((item["path"], item.get("module")) for item in items)
        for document, module in contexts:
            if seen[document, module] != 1:
                raise RuntimeError(f"expected one checked block in {document} for project module {module}")
        seen_sections = Counter((item["path"], item["line"]) for item in items
                                if "doc_prelude" in item or "doc_modules" in item or "parameters" in item)
        for document, line in sections:
            if seen_sections[document, line] != 1:
                raise RuntimeError(f"expected one checked block at {document}:{line} for document fixture")
    except (ValueError, subprocess.TimeoutExpired) as error:
        raise RuntimeError(str(error)) from error

    errors = []
    statuses = Counter(dict.fromkeys(("accepted", "expected-errors", "body-only", "blocked",
                                     "diagnostic-mismatch", "deferred", "design-invalid", "tool-error"), 0))
    markers = Counter(dict.fromkeys(("matched", "wrong-code", "missing", "deferred"), 0))
    for item in items:
        status = item["status"]
        statuses[status] += 1
        markers.update(expected["status"] for expected in item["expectations"])
        if status not in ("accepted", "expected-errors", "deferred"):
            diagnostics = item.get("diagnostics", [])
            first = diagnostics[0] if diagnostics else {}
            source = first.get("origin") == "source"
            finding = issue("compiler-" + status, item["path"],
                            first["line"] if source else item["line"],
                            (f"{first['code']}: {first['message']}" if first else status)
                            + "; see the compiler item for all observations")
            if source:
                finding["column"] = first["column"]
            errors.append(finding)
    return dict(items=items, total=len(items), checked=sum("check_exit" in item for item in items),
                statuses=dict(statuses), expectations=dict(markers), max_errors=MAX_ERRORS,
                compiler_sha256=sha256(salus.read_bytes()).hexdigest()), errors
