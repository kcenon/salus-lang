#include "navigation.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "editor_text.hpp"
#include "modules.hpp"
#include "recording.hpp"
#include "replay_fingerprint.hpp"
#include "scalar_io.hpp"

#include <ostream>

namespace salus::navigation {
namespace {

// LSP SymbolKind 값이다. ID는 이 단일 소스 스냅샷에만 한정된다.
enum SymbolKind { Method = 6, Field = 8, Enum = 10, FunctionSymbol = 12, Variable = 13, ConstantSymbol = 14,
                  EnumMember = 22, Struct = 23, TypeParameter = 26 };
struct Symbol {
    std::string name, detail;
    SymbolKind kind;
    Span selection, range;
    int parent;
    bool test = false;
    std::set<std::string> verifies;
    std::optional<std::string> test_id{};
};
struct Occurrence {
    Span range;
    int symbol; // 소스 정의가 없는 타입 지정 토큰(예: 내장 항목)이면 -1이다.
    bool declaration;
    std::string detail;
    std::optional<Span> definition;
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
    return {p, {p.line, p.column + static_cast<int>(length), p.file}}; // Salus 식별자는 ASCII다.
}

std::string signature(const Function& fn) {
    if (fn.name.starts_with('~')) return fn.name + "()";
    std::string s = std::string(fn.is_constexpr ? "constexpr fn " : fn.is_async ? "async fn " : "fn ") + fn.name;
    if (fn.type_parameter && !fn.uses_receiver_type_parameter) {
        s += "<";
        const auto tps = fn.all_type_parameters();
        const auto bounds = fn.all_type_bounds();
        for (std::size_t i = 0; i < tps.size(); ++i) {
            if (i) s += ", ";
            s += tps[i].name;
            if (i < bounds.size() && bounds[i]) s += ": " + bounds[i]->name;
        }
        s += ">";
    }
    s += "(";
    for (std::size_t i = 0; i < fn.params.size(); ++i) {
        if (i) s += ", ";
        s += i == 0 && fn.has_receiver() ?
            (fn.mutable_receiver() ? "&mut self" : fn.borrowed_receiver() ? "&self" : "self") :
            fn.params[i].name + ": " + fn.params[i].type.name;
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
        : program_(program), syntax_(syntax), analysis_(analysis) {
        for (const Constant& constant : program.constants) {
            if (constant.pos.file != 0) continue;
            const int id = add(constant.name, "const " + constant.name + ": " + constant.type.name,
                               ConstantSymbol, constant.pos);
            declare(constants_, constant.name, id);
        }
        for (const Structure& s : program.structures) {
            if (s.pos.file != 0) continue;
            std::string parameter;
            if (s.type_parameter) {
                parameter = "<";
                const auto tps = s.all_type_parameters();
                for (std::size_t i = 0; i < tps.size(); ++i) {
                    if (i) parameter += ", ";
                    parameter += tps[i].name;
                }
                parameter += ">";
            }
            const auto description = s.range_type ? "type " + s.name + " = " + s.range_type->base.name :
                s.type_alias ? "type " + s.name + " = " + s.type_alias->name :
                (s.variants ? "enum " : "struct ") + s.name + parameter;
            const int id = add(s.name, description,
                               s.variants ? Enum : Struct, s.pos);
            declare(structures_, s.name, id);
            for (const auto& binder : s.all_type_parameters()) {
                const int symbol = add(binder.name, "type parameter " + binder.name, TypeParameter, binder.pos, id);
                marker_symbols_[binder.name].emplace_back(Span{symbols[symbol].selection.end, symbols[id].range.end}, symbol);
            }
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
        for (const Function& fn : program.functions)
            if (fn.pos.file == 0) add_function(fn, lookup(structures_, fn.associated_type));
        for (const auto& [pos, test] : syntax.incomplete_tests) {
            auto& symbol = symbols[add(test.name, "#[test] fn " + test.name, FunctionSymbol, pos)];
            symbol.test = true;
            symbol.verifies = test.verifies;
            symbol.test_id = test.test_id;
        }
        std::map<std::string, const detail::StructInfo*> imported_types;
        if (!program.modules.empty()) {
            std::multimap<std::uint32_t, std::string> qualifiers;
            for (const auto& [name, file] : program.modules.front().imports) {
                qualifiers.emplace(file, name);
                direct_.insert(file);
            }
            for (const auto& [name, item] : program.modules.front().selections)
                direct_.insert(item.via);
            std::map<std::pair<std::uint32_t, std::string>, const detail::StructInfo*> nominal_types;
            for (const auto& [_, info] : analysis_.structures) {
                if (!info.decl || !info.decl->exported) continue;
                nominal_types.emplace(std::pair{info.decl->pos.file, info.decl->name}, &info);
                const auto [first, last] = qualifiers.equal_range(info.decl->pos.file);
                for (auto it = first; it != last; ++it)
                    imported_types.emplace(it->second + "::" + info.decl->name, &info);
            }
            for (const auto& [qualifier, target] : program.modules.front().imports)
                for (const auto& [name, item] : program.modules.at(target).reexports) {
                    if (item.kind != LinkedExport::Kind::Type) continue;
                    const auto origin = nominal_types.find({item.owner, item.member});
                    if (origin != nominal_types.end()) imported_types.emplace(qualifier + "::" + name, origin->second);
                }
            const auto& selections = program.modules.front().selections;
            for (const auto& [name, item] : selections) {
                if (item.kind != LinkedExport::Kind::Type) continue;
                const auto origin = nominal_types.find({item.owner, item.member});
                if (origin != nominal_types.end()) imported_types.emplace(name, origin->second);
            }
            const auto import_occurrences = [&](const std::string& name, const LinkedExport& item) {
                std::optional<Span> definition;
                std::string detail;
                const bool builtin = program.standard_geometry == item.owner;
                if (item.via == item.owner || (!builtin && direct_.contains(item.owner))) {
                    if (item.kind == LinkedExport::Kind::Type) {
                        const auto origin = nominal_types.find({item.owner, item.member});
                        if (builtin) detail = "struct med.geometry::" + item.member;
                        else if (origin != nominal_types.end()) definition = token(origin->second->decl->pos, item.member.size());
                    } else if (item.kind == LinkedExport::Kind::Constant) {
                        const auto constant = std::ranges::find_if(program.constants, [&](const Constant& c) {
                            return c.exported && c.pos.file == item.owner && c.name == item.member;
                        });
                        if (constant != program.constants.end()) definition = token(constant->pos, item.member.size());
                    } else if (item.kind == LinkedExport::Kind::Function) {
                        const auto fn = std::ranges::find_if(program.functions, [&](const Function& f) {
                            return f.exported && f.pos.file == item.owner && f.name == item.member;
                        });
                        if (fn != program.functions.end()) definition = token(fn->pos, item.member.size());
                    }
                } else {
                    const auto& next = program.modules.at(item.via).reexports.at(item.imported.name);
                    definition = token(next.binding, item.imported.name.size());
                }
                use(item.imported.pos, item.imported.name, -1, detail, definition);
                if (item.binding != item.imported.pos) use(item.binding, name, -1, detail, definition);
            };
            for (const auto& [name, item] : program.modules.front().reexports) import_occurrences(name, item);
            for (const auto& imported : program.imports) {
                if (!imported.selective() && imported.reexports.empty()) {
                    const auto linked = selections.find(std::string(imported.qualifier()));
                    if (linked != selections.end() && linked->second.imported.pos == imported.member_pos)
                        import_occurrences(linked->first, linked->second);
                }
                for (const auto& member : imported.selections) {
                    const auto& name = member.binding().name;
                    const auto linked = selections.find(name);
                    if (linked != selections.end()) import_occurrences(name, linked->second);
                }
            }
        }
        const auto type_occurrences = [&] {
            for (const FieldName& type : syntax_.type_names) {
                const int local = local_marker(type.pos, type.name);
                const auto found = imported_types.find(type.name);
                if (local >= 0) use(type.pos, type.name, local);
                else if (found == imported_types.end()) use(type.pos, type.name, lookup(structures_, type.name));
                else {
                    const auto& info = *found->second;
                    use(type.pos, last_name(type.name), -1, (info.decl->variants ? "enum " : "struct ") +
                        info.module + "::" + info.decl->name, foreign_definition(type.name, info.decl->pos, info.decl->name));
                }
            }
        };
        if (syntax_.local_type_ends.empty()) type_occurrences();
        for (const Constant& constant : program.constants)
            if (constant.pos.file == 0 && constant.initializer)
                expression(*constant.initializer, Scope{}, lookup(constants_, constant.name));
        for (const Function& fn : program.functions) if (fn.pos.file == 0) body(fn);
        for (const Structure& s : program.structures) if (s.pos.file == 0 && s.destructor) body(*s.destructor);
        if (!syntax_.local_type_ends.empty()) type_occurrences();
    }

    std::vector<Symbol> symbols;
    std::vector<Occurrence> occurrences;

private:
    using Scope = detail::Bindings<int>;

    Position name_pos(Position key) const {
        const auto found = syntax_.names.find(key);
        return found == syntax_.names.end() ? key : found->second;
    }
    const detail::ExprInfo* checked(const Expr& e) const {
        const auto it = analysis_.exprs.find(&e);
        return it == analysis_.exprs.end() ? nullptr : &it->second;
    }
    int local_marker(Position at, const std::string& name) const {
        const auto found = marker_symbols_.find(name);
        if (found == marker_symbols_.end()) return -1;
        const auto& declarations = found->second;
        for (auto it = declarations.rbegin(); it != declarations.rend(); ++it)
            if (it->first.start <= at && at < it->first.end) return it->second;
        return -1;
    }
    bool variant_shadowed(const std::string& path, Position at) const {
        const auto separator = path.find("::");
        return separator != path.npos && path.find("::", separator + 2) == path.npos &&
            local_marker(at, path.substr(0, separator)) >= 0;
    }
    // 다른 모듈에서는 직접 가져온 모듈의 재수출까지만 보여 준다. 원래 선언이 있는 모듈도
    // 별도로 가져왔다면 편집기가 그 경로를 직접 검증할 수 있다.
    std::optional<Span> foreign_definition(const std::string& path, Position original, const std::string& name) const {
        if (program_.standard_geometry != original.file && direct_.contains(original.file))
            return token(original, name.size());
        const auto sep = path.find("::");
        if (program_.modules.empty()) return std::nullopt;
        if (sep == path.npos) {
            const auto* selected = modules::selected_member(program_.modules, 0, path);
            if (!selected || selected->via == original.file ||
                selected->owner != original.file || selected->member != name) return std::nullopt;
            const auto& upstream = program_.modules.at(selected->via).reexports.at(selected->imported.name);
            return token(upstream.binding, selected->imported.name.size());
        }
        const auto& imports = program_.modules.front().imports;
        const auto module = imports.find(path.substr(0, sep));
        if (module == imports.end()) return std::nullopt;
        const auto& exports = program_.modules.at(module->second).reexports;
        const auto member = path.substr(sep + 2);
        const auto item = exports.find(member);
        if (item == exports.end()) return std::nullopt;
        return token(item->second.binding, member.size());
    }
    std::optional<Span> foreign_field(const Structure& structure, std::size_t index) const {
        if (program_.standard_geometry == structure.pos.file || !direct_.contains(structure.pos.file) ||
            index >= structure.fields.size()) return std::nullopt;
        const Parameter& member = structure.fields[index];
        return member.exported ? std::optional{token(member.pos, member.name.size())} : std::nullopt;
    }

    int add(const std::string& name, std::string description, SymbolKind kind, Position key, int parent = -1) {
        const Span selection = token(name_pos(key), name.size() - (kind == Method && name.starts_with('~') ? 1 : 0));
        const auto extent = syntax_.declarations.find(key);
        const int id = static_cast<int>(symbols.size());
        symbols.push_back({name, std::move(description), kind, selection,
                           extent == syntax_.declarations.end() ? selection : extent->second, parent, false, {}, {}});
        occurrences.push_back({selection, id, true, {}, {}});
        return id;
    }
    void use(Position p, const std::string& name, int id, std::string description = {}, std::optional<Span> definition = {}) {
        if (id >= 0 || !description.empty() || definition)
            occurrences.push_back({token(p, name.size()), id, false, std::move(description), definition});
    }
    void add_function(const Function& fn, int parent) {
        const bool associated = !fn.associated_type.empty();
        const bool method = fn.has_receiver() || fn.name.starts_with('~');
        const int id = add(associated ? last_name(fn.name) : fn.name, signature(fn),
                           method ? Method : FunctionSymbol, fn.pos, parent);
        symbols[id].test = fn.is_test;
        symbols[id].verifies = fn.trace.verifies;
        symbols[id].test_id = fn.trace.test_id;
        function_ids_.emplace(&fn, id);
        if (parent < 0) declare(functions_, fn.name, id);
        if (fn.type_parameter && !fn.uses_receiver_type_parameter) {
            for (const auto& binder : fn.all_type_parameters()) {
                const int symbol = add(binder.name, "type parameter " + binder.name, TypeParameter, binder.pos, id);
                marker_symbols_[binder.name].emplace_back(
                    Span{symbols[symbol].selection.end, symbols[id].range.end}, symbol);
            }
        }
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
            else {
                local(scope, p.name, p.name + ": " + p.type.name, p.pos, parent);
                if (fn.type_bound && fn.type_parameter && p.type.name == fn.type_parameter->name)
                    callback_parameters_.insert(*scope.find(p.name));
            }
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
            if (st.function) {
                add_function(*st.function, parent);
                body(*st.function);
                continue;
            }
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
            if (st.kind == Statement::Kind::LocalStructure) {
                const auto end = syntax_.local_type_ends.find(st.pos);
                if (end != syntax_.local_type_ends.end()) {
                    const auto description = st.range_type ? "type " + st.name + " = " + st.range_type->base.name :
                        st.type_alias ? "type " + st.name + " = " + st.type_alias->name :
                        "struct " + st.name;
                    const int id = add(st.name, description, Struct, st.pos, parent);
                    marker_symbols_[st.name].emplace_back(Span{symbols[id].range.end, end->second}, id);
                }
                continue;
            }
            if (st.kind != Statement::Kind::Let) continue;
            const auto checked = analysis_.locals.find(&st);
            std::string type = checked == analysis_.locals.end() ? st.annotation.name : detail::type_spelling(checked->second);
            const char* keyword = st.is_const ? "const " : st.is_mutable ? "var " : "let ";
            local(scope, st.name, keyword + st.name + (type.empty() ? "" : ": " + type), st.pos, parent);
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
    void pattern_local(const Pattern& p, Scope& scope, int parent, bool writable, const detail::Type* type = nullptr) {
        const auto checked = analysis_.patterns.find(&p);
        if (p.kind == Pattern::Kind::Binding && !analysis_.pattern_variant(p)) {
            if (const auto known = scope.locals.find(p.path); known != scope.locals.end()) {
                use(p.pos, p.path, known->second);
                return;
            }
            if (!type && checked != analysis_.patterns.end()) type = &checked->second.bindings.front().type;
            const auto description = type ? p.path + ": " + detail::type_spelling(*type) : p.path;
            local(scope, p.path, writable ? "var " + description : description, p.pos, parent);
        }
        const bool shadowed = p.kind == Pattern::Kind::Variant && variant_shadowed(p.path, p.pos);
        if (checked != analysis_.patterns.end() && !checked->second.builtin_owner.empty()) {
            const std::string owner(checked->second.builtin_owner);
            if (p.path.starts_with(owner + "::")) use(p.pos, owner, -1, owner);
            const auto& name = checked->second.variant->decl->name.name;
            use(p.variant_pos, name, -1, owner + "::" + name);
        } else if (p.kind == Pattern::Kind::Variant && !shadowed && p.path.find("::") != p.path.npos) {
            use_variant(p.path, p.pos, p.variant_pos);
        }
        for (std::size_t i = 0; i < p.fields.size(); ++i) {
            const auto& f = p.fields[i];
            if (!shadowed && !f.field.name.empty()) use(f.field.pos, f.field.name, field(p.path, f.field.name));
            const detail::Type* child = nullptr;
            if (checked != analysis_.patterns.end()) {
                const auto& info = checked->second;
                if (info.tuple) child = &info.tuple->fields.at(i);
                if (info.variant) child = &info.variant->fields.at(info.fields[i]);
            }
            pattern_local(f.pattern, scope, parent, writable, child);
        }
    }

    void pattern_locals(const std::vector<Pattern>& patterns, Scope& scope, int parent, bool writable = false) {
        for (const Pattern& p : patterns) pattern_local(p, scope, parent, writable);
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
        const detail::ExprInfo* info = checked(e);
        if (e.kind == K::Block || e.kind == K::Closure || e.kind == K::MoveClosure || e.kind == K::AsyncMove ||
            e.closure_invocation) {
            if (e.closure_invocation)
                for (const Expr& arg : e.args) expression(arg, scope, parent);
            Scope nested{&scope, {}};
            const auto& params = info && info->closure && e.closure_invocation ? info->closure->body.params : e.params;
            for (const auto& param : params)
                local(nested, param.name, param.type.name.empty() ? param.name : param.name + ": " + param.type.name,
                      param.pos, parent);
            const auto& body = info && info->closure ? info->closure->body.body : e.body;
            statements(body, nested, parent);
            return;
        }
        for (const Expr& arg : e.args) expression(arg, scope, parent);
        const detail::Type* type = info ? &info->type : nullptr;
        if (e.kind == K::Call && info && info->closure) {
            if (const int* id = scope.find(e.text)) use(name_pos(e.pos), e.text, *id);
        } else if (info && info->variant && detail::is_option(info->type)) {
            if (e.text.starts_with("Option::")) use(e.pos, "Option", -1, "Option");
            use(name_pos(e.pos), info->variant->decl->name.name, -1, e.text + " -> " + detail::type_spelling(info->type));
        } else if ((e.kind == K::Name || e.kind == K::Call || e.kind == K::Construct) &&
                   variants_.contains(e.text) && !variant_shadowed(e.text, e.pos)) {
            use_variant(e.text, e.pos, name_pos(e.pos));
            for (const FieldName& f : e.fields) use(f.pos, f.name, field(e.text, f.name));
        } else if (e.kind == K::Name) {
            if (info && info->constant) {
                const Constant& constant = *info->constant;
                if (constant.pos.file == 0) use(e.pos, e.text, lookup(constants_, constant.name));
                else
                    use(name_pos(e.pos), last_name(e.text), -1,
                        "const " + program_.modules.at(constant.pos.file).name + "::" + constant.name + ": " +
                        detail::type_spelling(info->type), foreign_definition(e.text, constant.pos, constant.name));
            } else if (const int* id = scope.find(e.text))
                use(e.pos, e.text, *id, e.text == "self" && type ? "self: " + detail::type_spelling(*type) : "");
        } else if (e.kind == K::Construct) {
            const std::string path = e.text.substr(0, e.text.find("::<"));
            const int local = local_marker(e.pos, path);
            if (local >= 0) {
                use(e.pos, path, local);
            } else if (type && type->kind == detail::Kind::Struct && type->structure->decl->pos.file != 0) {
                const Structure& decl = *type->structure->decl;
                const bool imported_struct = !info->variant && decl.exported;
                use(name_pos(e.pos), last_name(path), -1, detail::type_spelling(*type),
                    imported_struct ? foreign_definition(path, decl.pos, decl.name) : std::nullopt);
                if (imported_struct) for (std::size_t i = 0; i < e.fields.size(); ++i) {
                    const auto& f = e.fields[i];
                    const std::size_t field_idx = info->field_indices.at(i);
                    const std::string field_detail = field_idx < type->structure->fields.size()
                        ? f.name + ": " + detail::type_spelling(type->structure->fields[field_idx])
                        : std::string{};
                    use(f.pos, f.name, -1, field_detail, foreign_field(decl, field_idx));
                }
            } else {
                const bool specialized = type && type->kind == detail::Kind::Struct && type->structure->type_argument;
                use(e.pos, path, lookup(structures_, path), specialized ? detail::type_spelling(*type) : "");
                for (const FieldName& f : e.fields) use(f.pos, f.name, field(path, f.name));
            }
        } else if (e.kind == K::Field) {
            const auto* receiver = checked(e.args.front());
            if (receiver) {
                if (const auto* st = receiver->type.struct_info()) {
                    const Structure& decl = *st->decl;
                    if (st->is_tuple() && type) use(e.pos, e.text, -1, e.text + ": " + detail::type_spelling(*type));
                    else if (decl.pos.file == 0) use(e.pos, e.text, field(decl.name, e.text));
                    else if (type) use(e.pos, e.text, -1, e.text + ": " + detail::type_spelling(*type),
                                       foreign_field(decl, info->field_index));
                }
            }
        } else if ((e.kind == K::Call && !e.indirect_call) || e.kind == K::Method) {
            int target = e.kind == K::Call ? lookup(functions_, e.text) : -1;
            if (e.kind == K::Call && !e.closure_invocation)
                if (const int* local = scope.find(e.text); local &&
                    ((info && info->closure) || callback_parameters_.contains(*local))) target = *local;
            const Function* source = info ? (info->method_template ? info->method_template : info->callee) : nullptr;
            if (source) {
                const auto it = function_ids_.find(source);
                if (it != function_ids_.end()) target = it->second;
            }
            std::optional<Span> definition;
            if (source && source->exported) {
                const Function& callee = *source;
                definition = foreign_definition(e.text, callee.pos, last_name(callee.name));
                // 간접 공개된 연관 함수는 실제 모듈 대신 접근에 사용한 타입 재수출을 보여 준다.
                if (!definition && !callee.associated_type.empty())
                    definition = foreign_definition(e.text.substr(0, e.text.rfind("::")), callee.pos,
                                                    callee.associated_type);
            }
            std::string description;
            if (type && (target < 0 || info->method_template)) {
                description = e.text;
                if (e.method_type_argument) description += "::<" + e.method_type_argument->name + ">";
                description += " -> " + (info->builtin == detail::Builtin::StringFrom ?
                    "String" : detail::type_spelling(*type));
            }
            use(name_pos(e.pos), last_name(e.text), target, std::move(description), definition);
        } else if (type && (e.kind == K::Number || e.kind == K::Boolean)) {
            use(e.pos, e.text, -1, detail::type_spelling(*type));
        }
    }

    const Program& program_;
    const Syntax& syntax_;
    const detail::Analysis& analysis_;
    Names functions_, structures_, variants_, constants_;
    std::set<std::uint32_t> direct_;
    std::map<std::string, Names> fields_;
    std::map<std::string, std::vector<std::pair<Span, int>>> marker_symbols_;
    std::map<const Function*, int> function_ids_;
    std::set<int> callback_parameters_;
};

std::string json_position(Position p) {
    return "{\"line\":" + std::to_string(p.line - 1) + ",\"character\":" + std::to_string(p.column - 1) + "}";
}

struct DefinitionSource {
    std::map<Position, Position> positions;
    std::string digest;

    // 저장 원문의 파서 좌표를 LSP의 UTF-16 좌표로 옮긴다. 편집기와 나눌 해시도
    // BOM과 줄바꿈 차이를 없앤 텍스트에서 만들되 요청한 위치를 모두 찾은 경우에만 보낸다.
    void locate(std::string_view saved, std::uint32_t file) {
        if (!valid_utf8(saved)) return;
        if (saved.starts_with("\xEF\xBB\xBF")) saved.remove_prefix(3);
        Position parsed{1, 1, file}, view;
        auto next = positions.begin();
        const auto record = [&] {
            if (next != positions.end() && next->first == parsed) (next++)->second = view;
        };
        std::string normalized;
        normalized.reserve(saved.size());
        for (std::size_t i = 0; i < saved.size(); ++i) {
            const auto byte = static_cast<unsigned char>(saved[i]);
            const bool crlf = byte == '\r' && i + 1 < saved.size() && saved[i + 1] == '\n';
            if (!crlf) normalized += byte == '\r' ? '\n' : saved[i];
            if ((byte & 0xC0) == 0x80) continue;
            record();
            // 컴파일러는 LF만 줄바꿈으로 세고, 편집기는 단독 CR도 줄바꿈으로 센다.
            if (byte == '\n') { ++parsed.line; parsed.column = 1; }
            else ++parsed.column;
            if (byte == '\n' || (byte == '\r' && !crlf)) { ++view.line; view.column = 1; }
            else if (!crlf) view.column += byte >= 0xF0 ? 2 : 1;
        }
        record();
        if (next == positions.end()) digest = replay::source_digest(normalized);
    }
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
    std::vector<modules::File> files(1);
    const auto link_standard = [&] {
        files.resize(1);
        try { modules::link_standard(program); }
        catch (const Diagnostic&) { /* 편집 중에도 파싱할 수 있는 다른 선언은 보존한다. */ }
    };
    if (module_root && modules::first_local_import(program)) {
        // 방문이 모두 끝난 뒤에만 로더가 선언을 합친다. 실패하면 편집 버퍼의 부분 구문을 그대로 검사한다.
        try { modules::link(program, module_root, files, module_source); }
        catch (const Diagnostic&) { link_standard(); }
    } else link_standard();
    detail::Analysis analysis;
    if (!detail::analyze_document(program, analysis) && !program.modules.empty()) {
        // 가져온 선언이 전체 분석을 막아도 현재 문서의 구문과 독립적으로 검사할 수 있는 본문은 보존한다.
        analysis = {};
        program.functions.resize(local_functions);
        program.structures.resize(local_structures);
        program.modules.clear();
        program.standard_geometry.reset();
        program.standard_geometry_only = false;
        link_standard();
        detail::analyze_document(program, analysis);
    }
    const Index index(program, syntax, analysis);
    std::map<std::uint32_t, DefinitionSource> definitions;
    for (const Occurrence& o : index.occurrences) if (o.definition) {
        auto& locations = definitions[o.definition->start.file].positions;
        locations.try_emplace(o.definition->start);
        locations.try_emplace(o.definition->end);
    }
    for (auto& [file, def] : definitions) def.locate(files.at(file).text, file);
    std::erase_if(definitions, [](const auto& item) { return item.second.digest.empty(); });
    const editor::EditorColumns columns(source);
    const bool bom = source.starts_with("\xEF\xBB\xBF");
    auto position = [&](Position p) {
        p.column = columns.get(p) + (bom && p.line == 1 ? 1 : 0);
        return json_position(p);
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
        if (s.test_id) {
            item += ",\"test_id\":";
            editor::json_string(item, *s.test_id);
        }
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
        const auto found = o.definition ? definitions.find(o.definition->start.file) : definitions.end();
        if (o.symbol < 0 && o.detail.empty() && found == definitions.end()) continue;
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
        if (found != definitions.end()) {
            const auto& positions = found->second.positions;
            output << ",\"definition\":{\"source\":" << found->first << ",\"range\":{\"start\":"
                   << json_position(positions.at(o.definition->start)) << ",\"end\":"
                   << json_position(positions.at(o.definition->end)) << "}}";
        }
        output << '}';
    }
    output << ']';
    if (syntax.missing_module) output << ",\"missingModule\":" << position(*syntax.missing_module);
    if (!definitions.empty()) {
        output << ",\"definitionSources\":{";
        first = true;
        for (const auto& [file, def] : definitions) {
            std::string relative = files.at(file).module;
            std::replace(relative.begin(), relative.end(), '.', '/');
            if (!first) output << ',';
            first = false;
            output << '"' << file << "\":{\"path\":" << editor::json_quoted(relative + ".sal")
                   << ",\"sha256\":" << editor::json_quoted(def.digest) << '}';
        }
        output << '}';
    }
    output << "}\n";
}

} // namespace salus::navigation
