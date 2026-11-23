#include "navigation.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "editor_text.hpp"
#include "modules.hpp"
#include "recording.hpp"

#include <ostream>

namespace salus::navigation {
namespace {

// LSP SymbolKind 값이다. ID는 이 단일 소스 스냅샷에만 한정된다.
enum SymbolKind { Method = 6, Field = 8, Enum = 10, FunctionSymbol = 12, Variable = 13, EnumMember = 22, Struct = 23 };
struct Symbol {
    std::string name, detail;
    SymbolKind kind;
    Span selection, range;
    int parent;
    bool test = false;
    std::set<std::string> verifies;
};
struct Occurrence {
    Span range;
    int symbol; // 소스 정의가 없는 타입 지정 토큰(예: 내장 항목)이면 -1이다.
    bool declaration;
    std::string detail;
};

std::optional<std::string> module_source(const std::string& path) {
#ifdef _WIN32
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return std::nullopt;
    return cli::read_file(path);
#else
    return replay::regular_file(path);
#endif
}

Span token(Position p, std::size_t length) {
    return {p, {p.line, p.column + static_cast<int>(length)}}; // Salus 식별자는 ASCII다.
}

std::string signature(const Function& fn) {
    if (fn.name.starts_with('~')) return fn.name + "()";
    std::string s = std::string(fn.is_async ? "async fn " : "fn ") + fn.name + "(";
    for (std::size_t i = 0; i < fn.params.size(); ++i) {
        if (i) s += ", ";
        s += fn.params[i].name + ": " + fn.params[i].type.name;
    }
    return s + ") -> " + fn.result.name;
}

using Names = std::map<std::string, int>;
int lookup(const Names& names, const std::string& name) {
    const auto it = names.find(name);
    return it == names.end() ? -1 : it->second;
}
std::string last_name(const std::string& path) {
    const auto separator = path.rfind("::");
    return separator == path.npos ? path : path.substr(separator + 2);
}
void declare(Names& names, const std::string& name, int id) {
    const auto [it, added] = names.emplace(name, id);
    if (!added) it->second = -1; // 유효하지 않은 중복 항목에는 고유한 목적지가 없다.
}

class Index {
public:
    Index(const Program& program, const Syntax& syntax, const detail::Analysis& analysis)
        : syntax_(syntax), analysis_(analysis) {
        for (const Structure& s : program.structures) {
            if (s.pos.file != 0) continue;
            const int id = add(s.name, (s.variants ? "enum " : "struct ") + s.name, s.variants ? Enum : Struct, s.pos);
            declare(structures_, s.name, id);
            if (s.variants) for (const EnumVariant& v : *s.variants) {
                const std::string path = s.name + "::" + v.name.name;
                const int member = add(v.name.name, path, EnumMember, v.name.pos, id);
                declare(variants_, path, member);
                for (const Parameter& f : v.fields) if (!f.name.empty())
                    declare(fields_[path], f.name, add(f.name, f.name + ": " + f.type.name, Field, f.pos, member));
            }
            for (const Parameter& f : s.fields) {
                declare(fields_[s.name], f.name, add(f.name, f.name + ": " + f.type.name, Field, f.pos, id));
            }
            if (s.destructor) add_function(*s.destructor, id);
        }
        for (const Function& fn : program.functions) if (fn.pos.file == 0) add_function(fn, -1);
        for (const auto& [pos, test] : syntax.incomplete_tests) {
            auto& symbol = symbols[add(test.name, "#[test] fn " + test.name, FunctionSymbol, pos)];
            symbol.test = true;
            symbol.verifies = test.verifies;
        }
        std::map<std::string, const detail::StructInfo*> imported_types;
        if (!program.modules.empty()) {
            std::map<std::uint32_t, std::string> qualifiers;
            for (const auto& [name, file] : program.modules.front().imports) qualifiers.emplace(file, name);
            for (const auto& [_, info] : analysis_.structures) {
                if (!info.decl || !info.decl->exported) continue;
                const auto qualifier = qualifiers.find(info.decl->pos.file);
                if (qualifier != qualifiers.end()) imported_types.emplace(qualifier->second + "::" + info.decl->name, &info);
            }
        }
        for (const FieldName& type : syntax_.type_names) {
            const auto found = imported_types.find(type.name);
            if (found == imported_types.end()) use(type.pos, type.name, lookup(structures_, type.name));
            else {
                const auto& info = *found->second;
                use(type.pos, info.decl->name, -1, (info.decl->variants ? "enum " : "struct ") +
                    info.module + "::" + info.decl->name);
            }
        }
        for (const Function& fn : program.functions) if (fn.pos.file == 0) body(fn);
        for (const Structure& s : program.structures) if (s.pos.file == 0 && s.destructor) body(*s.destructor);
    }

    std::vector<Symbol> symbols;
    std::vector<Occurrence> occurrences;

private:
    using Scope = detail::Bindings<int>;

    Position name_pos(Position key) const {
        const auto found = syntax_.names.find(key);
        return found == syntax_.names.end() ? key : found->second;
    }
    const detail::Type* resolved(const Expr& e) const {
        const auto it = analysis_.exprs.find(&e);
        return it == analysis_.exprs.end() ? nullptr : &it->second.type;
    }

    int add(const std::string& name, std::string description, SymbolKind kind, Position key, int parent = -1) {
        const Span selection = token(name_pos(key), name.size() - (kind == Method ? 1 : 0));
        const auto extent = syntax_.declarations.find(key);
        const int id = static_cast<int>(symbols.size());
        symbols.push_back({name, std::move(description), kind, selection,
                           extent == syntax_.declarations.end() ? selection : extent->second, parent, false, {}});
        occurrences.push_back({selection, id, true, {}});
        return id;
    }
    void use(Position p, const std::string& name, int id, std::string description = {}) {
        if (id >= 0 || !description.empty())
            occurrences.push_back({token(p, name.size()), id, false, std::move(description)});
    }
    void add_function(const Function& fn, int parent) {
        const int id = add(fn.name, signature(fn), parent < 0 ? FunctionSymbol : Method, fn.pos, parent);
        symbols[id].test = fn.is_test;
        symbols[id].verifies = fn.trace.verifies;
        function_ids_.emplace(&fn, id);
        if (parent < 0) declare(functions_, fn.name, id);
    }
    void local(Scope& scope, const std::string& name, const std::string& description, Position anchor, int parent) {
        const int id = add(name, description, Variable, anchor, parent);
        const auto [it, added] = scope.locals.emplace(name, id);
        if (!added) it->second = -1;
    }
    void body(const Function& fn) {
        const int parent = function_ids_.at(&fn);
        Scope scope;
        for (const Parameter& p : fn.params) {
            if (p.name == "self") scope.locals.emplace(p.name, symbols[parent].parent); // 암시적 소멸자 수신자다.
            else local(scope, p.name, p.name + ": " + p.type.name, p.pos, parent);
        }
        for (const Contract& c : fn.contracts) {
            Scope predicate{&scope, {}};
            if (!c.binding.empty()) local(predicate, c.binding, c.binding + ": " + fn.result.name, c.pos, parent);
            expression(c.predicate, predicate, parent);
        }
        statements(fn.body, scope, parent);
    }
    void statements(const std::vector<Statement>& list, Scope& scope, int parent) {
        for (const Statement& st : list) {
            for (const Expr& e : st.values) expression(e, scope, parent);
            if (st.kind == Statement::Kind::LetElse) {
                Scope matched{&scope, {}};
                pattern_locals(st.patterns, matched, parent, st.is_mutable);
                for (const auto& [name, id] : matched.locals) {
                    const auto [it, added] = scope.locals.emplace(name, id);
                    if (!added) it->second = -1;
                }
                continue;
            }
            if (st.kind != Statement::Kind::Let) continue;
            const auto checked = analysis_.locals.find(&st);
            std::string type = checked == analysis_.locals.end() ? st.annotation.name : detail::type_spelling(checked->second);
            local(scope, st.name, (st.is_mutable ? "var " : "let ") + st.name + (type.empty() ? "" : ": " + type), st.pos, parent);
        }
    }
    int field(const std::string& structure, const std::string& name) const {
        const auto it = fields_.find(structure);
        if (it == fields_.end() || (lookup(structures_, structure) < 0 && lookup(variants_, structure) < 0)) return -1;
        return lookup(it->second, name);
    }
    void use_variant(const std::string& path, Position owner, Position member) {
        const auto sep = path.find("::");
        const auto name = path.substr(0, sep);
        use(owner, name, lookup(structures_, name));
        use(member, path.substr(sep + 2), lookup(variants_, path));
    }
    void pattern_locals(const std::vector<Pattern>& patterns, Scope& scope, int parent, bool writable = false) {
        for (const Pattern& p : patterns) {
            if (p.kind == Pattern::Kind::Variant) use_variant(p.path, p.pos, p.variant_pos);
            const auto checked = analysis_.patterns.find(&p);
            const auto binder = [&](const FieldName& name, const detail::Type* type) {
                if (name.name == "_") return;
                if (const auto known = scope.locals.find(name.name); known != scope.locals.end()) {
                    use(name.pos, name.name, known->second);
                    return;
                }
                const auto description = type ? name.name + ": " + detail::type_spelling(*type) : name.name;
                local(scope, name.name, writable ? "var " + description : description, name.pos, parent);
            };
            if (p.kind == Pattern::Kind::Binding) {
                binder({p.pos, p.path}, checked == analysis_.patterns.end() ? nullptr : &checked->second.bindings.front().type);
            }
            for (std::size_t i = 0; i < p.fields.size(); ++i) {
                const auto& f = p.fields[i];
                if (!f.field.name.empty()) use(f.field.pos, f.field.name, field(p.path, f.field.name));
                const detail::Type* type = nullptr;
                if (checked != analysis_.patterns.end()) {
                    const auto& v = *checked->second.variant;
                    type = &v.fields.at(p.form == VariantForm::Record ? v.field_indices.at(f.field.name) : i);
                }
                binder(f.binder, type);
            }
        }
    }
    void expression(const Expr& e, const Scope& scope, int parent) {
        using K = Expr::Kind;
        if (e.kind == K::Match || e.kind == K::IfLet || e.kind == K::WhileLet || e.kind == K::For) {
            expression(e.args.front(), scope, parent);
            for (const MatchArm& arm : e.arms) {
                Scope local_scope{&scope, {}};
                pattern_locals(arm.patterns, local_scope, parent);
                if (arm.guard) expression(e.args[*arm.guard], local_scope, parent);
                expression(e.args[arm.value], local_scope, parent);
            }
            return;
        }
        if (e.kind == K::Scope || e.kind == K::Timeout) {
            if (e.kind == K::Timeout) expression(e.args.front(), scope, parent);
            Scope nested{&scope, {}};
            local(nested, e.text, e.text + ": task scope", e.pos, parent);
            expression(e.args.back(), nested, parent);
            return;
        }
        if (e.kind == K::Block) {
            Scope nested{&scope, {}};
            statements(e.body, nested, parent);
            return;
        }
        for (const Expr& arg : e.args) expression(arg, scope, parent);
        const detail::Type* type = resolved(e);
        if ((e.kind == K::Name || e.kind == K::Call || e.kind == K::Construct) && variants_.contains(e.text)) {
            use_variant(e.text, e.pos, name_pos(e.pos));
            for (const FieldName& f : e.fields) use(f.pos, f.name, field(e.text, f.name));
        } else if (e.kind == K::Name) {
            if (const int* id = scope.find(e.text))
                use(e.pos, e.text, *id, e.text == "self" && type ? "self: " + detail::type_spelling(*type) : "");
        } else if (e.kind == K::Construct) {
            if (type && type->kind == detail::Kind::Struct && type->structure->decl->pos.file != 0)
                use(name_pos(e.pos), last_name(e.text), -1, detail::type_spelling(*type));
            else use(e.pos, e.text, lookup(structures_, e.text));
            for (const FieldName& f : e.fields) use(f.pos, f.name, field(e.text, f.name));
        } else if (e.kind == K::Field) {
            const auto* receiver = resolved(e.args.front());
            if (receiver && receiver->kind == detail::Kind::Struct) {
                if (receiver->structure->decl->pos.file == 0)
                    use(e.pos, e.text, field(receiver->structure->decl->name, e.text));
                else if (type) use(e.pos, e.text, -1, e.text + ": " + detail::type_spelling(*type));
            }
        } else if (e.kind == K::Call || e.kind == K::Method) {
            const int target = e.kind == K::Call ? lookup(functions_, e.text) : -1;
            use(name_pos(e.pos), last_name(e.text), target, target < 0 && type ? e.text + " -> " + detail::type_spelling(*type) : "");
        } else if (type && (e.kind == K::Number || e.kind == K::Boolean)) {
            use(e.pos, e.text, -1, detail::type_spelling(*type));
        }
    }

    const Syntax& syntax_;
    const detail::Analysis& analysis_;
    Names functions_, structures_, variants_;
    std::map<std::string, Names> fields_;
    std::map<const Function*, int> function_ids_;
};

} // namespace

// 현재 편집 버퍼를 파싱해 선언과 사용 범위를 연결한다. 이름 가리기와 UTF-16 열을 반영한 결과를 편집기에 돌려준다.
void inspect(std::string_view source, std::ostream& output, const std::optional<std::filesystem::path>& module_root) {
    // LSP는 CR, LF, CRLF를 줄 경계로 취급한다. 이 메모리 내 편집기 스냅샷만
    // 정규화한다. 명령줄 컴파일은 여전히 저장된 그대로의 파일을 본다.
    std::string normalized;
    if (source.find('\r') != source.npos) {
        normalized.reserve(source.size());
        for (std::size_t i = 0; i < source.size(); ++i) {
            if (source[i] == '\r' && i + 1 < source.size() && source[i + 1] == '\n') continue;
            normalized += source[i] == '\r' ? '\n' : source[i];
        }
        source = normalized;
    }
    Syntax syntax;
    Program program = parse_document(source, syntax);
    const auto local_functions = program.functions.size(), local_structures = program.structures.size();
    if (module_root && modules::first_local_import(program)) {
        // 방문이 모두 끝난 뒤에만 로더가 선언을 합친다. 실패하면 편집 버퍼의 부분 구문을 그대로 검사한다.
        std::vector<modules::File> files(1);
        try { modules::link(program, module_root, files, module_source); }
        catch (const Diagnostic&) { /* 편집 중 없거나 깨진 의존성이 있을 수 있다. */ }
    }
    detail::Analysis analysis;
    if (!detail::analyze_document(program, analysis) && !program.modules.empty()) {
        // 가져온 선언이 전체 분석을 막아도 현재 문서의 구문과 독립적으로 검사할 수 있는 본문은 보존한다.
        analysis = {};
        program.functions.resize(local_functions);
        program.structures.resize(local_structures);
        program.modules.clear();
        detail::analyze_document(program, analysis);
    }
    const Index index(program, syntax, analysis);
    const editor::EditorColumns columns(source);
    const bool bom = source.starts_with("\xEF\xBB\xBF");
    auto position = [&](Position p) {
        const int offset = columns.get(p) - 1 + (bom && p.line == 1 ? 1 : 0);
        return "{\"line\":" + std::to_string(p.line - 1) + ",\"character\":" + std::to_string(offset) + "}";
    };
    auto range = [&](Span span) {
        return "{\"start\":" + position(span.start) + ",\"end\":" + position(span.end) + "}";
    };
    output << "{\"version\":1,\"testDiscovery\":1,\"symbols\":[";
    bool first = true;
    for (const Symbol& s : index.symbols) {
        std::string item = "{\"name\":";
        editor::json_string(item, s.name);
        item += ",\"detail\":";
        editor::json_string(item, s.detail);
        if (s.test) item += ",\"test\":true";
        if (!s.verifies.empty()) item += ",\"verifies\":" + editor::json_ids(s.verifies);
        if (!first) output << ',';
        first = false;
        output << item << ",\"kind\":" << s.kind << ",\"range\":" << range(s.range)
               << ",\"selectionRange\":" << range(s.selection);
        if (s.parent >= 0) output << ",\"parent\":" << s.parent;
        output << '}';
    }
    output << "],\"occurrences\":[";
    first = true;
    for (const Occurrence& o : index.occurrences) {
        if (!first) output << ',';
        first = false;
        output << "{\"range\":" << range(o.range);
        if (o.symbol >= 0) output << ",\"symbol\":" << o.symbol;
        if (o.declaration) output << ",\"declaration\":true";
        if (!o.detail.empty()) {
            std::string text;
            editor::json_string(text, o.detail);
            output << ",\"detail\":" << text;
        }
        output << '}';
    }
    output << ']';
    if (syntax.missing_module) output << ",\"missingModule\":" << position(*syntax.missing_module);
    output << "}\n";
}

} // namespace salus::navigation
