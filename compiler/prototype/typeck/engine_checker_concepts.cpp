#include "engine_checker.hpp"

namespace salus::engine_detail {

void Checker::mention_text(std::string_view text, Mentions& m) {
    const auto word = [&](std::size_t at) {
        return at < text.size() && (std::isalnum(static_cast<unsigned char>(text[at])) || text[at] == '_');
    };
    for (std::size_t i = 0; i < text.size();) {
        if (!word(i)) {
            ++i;
            continue;
        }
        std::size_t end = i;
        while (word(end)) ++end;
        m.names.emplace(text.substr(i, end - i));
        i = end;
    }
}

void Checker::mention_type_expr(const TypeExpr& type, Mentions& m) {
    mention_text(type.base, m);
    mention_text(type.unit, m);
    if (type.inner) mention_type_expr(*type.inner, m);
    for (const auto& arg : type.args) mention_type_expr(arg, m);
}

void Checker::mention_expr(const Expr& e, Mentions& m) {
    using K = Expr::Kind;
    if (e.kind == K::Return || e.kind == K::Propagate || e.kind == K::OptionalChain) m.returns = true;
    if (e.method_type_argument) {
        m.type_argument = true;
        mention_type_expr(*e.method_type_argument, m);
    }
    for (const auto& extra_arg : e.extra_method_type_arguments) {
        m.type_argument = true;
        mention_type_expr(extra_arg, m);
    }
    if (e.cast_type) {
        mention_type_expr(*e.cast_type, m);
    } else if (e.kind != K::Number && e.kind != K::String && e.kind != K::Char &&
               e.kind != K::Boolean && e.kind != K::Unit && e.kind != K::CodeLiteral) {
        mention_text(e.text, m);
    }
    if (e.path_generic) {
        m.type_argument = true;
        mention_text(e.path_generic->base, m);
        mention_text(e.path_generic->rest, m);
        for (const auto& arg : e.path_generic->args) mention_type_expr(arg, m);
    }
    mention_text(e.unit, m);
    mention_type_expr(e.closure_result, m);
    for (const auto& field : e.fields) mention_text(field.name, m);
    for (const auto& label : e.argument_labels) mention_text(label.name, m);
    for (const auto& parameter : e.params) {
        mention_text(parameter.name, m);
        mention_type_expr(parameter.type, m);
    }
    for (const auto& arm : e.arms)
        for (const auto& pattern : arm.patterns) mention_pattern(pattern, m);
    for (const auto& argument : e.args) mention_expr(argument, m);
    for (const auto& statement : e.body) mention_statement(statement, m);
}

void Checker::mention_function(const Function& fn, Mentions& m) {
    mention_text(fn.name, m);
    for (const auto& parameter : fn.params) {
        mention_text(parameter.name, m);
        mention_type_expr(parameter.type, m);
    }
    mention_type_expr(fn.result, m);
    for (const auto& statement : fn.body) mention_statement(statement, m);
    for (const auto& clause : fn.contracts) {
        mention_text(clause.binding, m);
        mention_expr(clause.predicate, m);
    }
    for (const auto& parameter_default : fn.defaults)
        if (parameter_default) mention_function(*parameter_default, m);
}

void Checker::mention_statement(const Statement& st, Mentions& m) {
    if (st.kind == Statement::Kind::Return || st.kind == Statement::Kind::Tail) m.returns = true;
    mention_text(st.name, m);
    mention_type_expr(st.annotation, m);
    if (st.type_alias) mention_type_expr(*st.type_alias, m);
    for (const auto& value : st.values) mention_expr(value, m);
    for (const auto& pattern : st.patterns) mention_pattern(pattern, m);
    if (st.function) mention_function(*st.function, m);
    if (st.range_type) {
        mention_type_expr(st.range_type->base, m);
        mention_expr(st.range_type->interval, m);
    }
}

Checker::DefinitionTaint Checker::definition_taint(const Function& fn) {
    DefinitionTaint taint;
    taint.names = {fn.type_parameter->name};
    for (const auto& parameter : fn.params) {
        Mentions type;
        mention_type_expr(parameter.type, type);
        if (touches(type, taint.names)) taint.names.insert(parameter.name);
    }
    Mentions result;
    mention_type_expr(fn.result, result);
    // 추론하는 결과 타입(`Result<_>`)은 표기에 `T`가 없어도 추론된 성공 타입이 `T`일 수 있다.
    taint.result = touches(result, taint.names) || result.names.contains("_");
    for (const auto& statement : fn.body) {
        Mentions m;
        mention_statement(statement, m);
        const bool tainted = m.type_argument || (taint.result && m.returns) || touches(m, taint.names);
        taint.statements.push_back(tainted);
        if (tainted) taint.names.insert(m.names.begin(), m.names.end());
    }
    Mentions contracts;
    for (const auto& clause : fn.contracts) {
        mention_text(clause.binding, contracts);
        mention_expr(clause.predicate, contracts);
    }
    taint.contracts = contracts.type_argument || touches(contracts, taint.names);
    return taint;
}

std::optional<Diagnostic> Checker::probe_generic_definition(const Function& fn, Type argument,
                                                       const DefinitionTaint& taint) const {
    Analysis scratch;
    Checker checker(program_, scratch, marker_identities_, compiled_cell_);
    checker.doc_omissions_ = doc_omissions_;
    checker.probe_root_ = &fn;
    try {
        checker.collect_declarations();
        checker.specialize_method(fn, std::vector<Type>(fn.all_type_parameters().size(), argument), fn.pos, true);
        return std::nullopt;
    } catch (const Diagnostic& diagnostic) {
        // 다른 함수의 본문(다른 제네릭 메서드의 특수화, 지연 검사한 최상위 함수)에서 난 오류는 그 함수의 몫이다.
        if (checker.probe_foreign_failure_ || checker.top_level_origin()) return std::nullopt;
        switch (checker.probe_phase_) {
        case ProbePhase::Statements: {
            const std::size_t at = checker.probe_statement_;
            if (at < fn.body.size()) {
                if (taint.statements[at]) return std::nullopt;
                return diagnostic;
            }
            // 모든 문장을 지난 뒤의 미사용 바인딩 진단이다. 그 이름을 적은 문장이 모두 닿지 않아야 한다.
            if (!diagnostic.unused_binding) return std::nullopt;
            for (const Statement& st : fn.body) {
                const bool patterned = st.kind == Statement::Kind::LetElse;
                if (st.kind != Statement::Kind::Let && !patterned) continue;
                const auto& name = patterned ? st.patterns.front().path : st.name;
                const Position pos = patterned ? st.patterns.front().pos : st.name_pos;
                if (pos != diagnostic.pos) continue;
                if (taint.names.contains(name)) return std::nullopt;
                return diagnostic;
            }
            return std::nullopt;
        }
        case ProbePhase::AfterStatements:
            // 결과 타입 누락처럼 본문 전체에 걸린 진단이다. 본문 전체가 닿지 않을 때만 보고한다.
            if (std::ranges::none_of(taint.statements, std::identity{}) && !taint.result && !taint.contracts)
                return diagnostic;
            return std::nullopt;
        case ProbePhase::Before:
        case ProbePhase::Moves:
            // 서명·기본식·진입 조건과 이동 검사는 `T`의 타입과 복사 여부에 기댈 수 있어 보고하지 않는다.
            return std::nullopt;
        }
        return std::nullopt;
    }
}

std::optional<Diagnostic> Checker::probe_bounded_generic_definition(std::size_t fn_index) const {
    const Function& orig_fn = program_.functions[fn_index];
    const auto tps = orig_fn.all_type_parameters();
    const auto bounds = orig_fn.all_type_bounds();
    if (tps.empty()) return std::nullopt;

    const auto replace_ident = [](std::string text, std::string_view needle, std::string_view repl) {
        if (needle.empty()) return text;
        std::size_t pos = 0;
        while ((pos = text.find(needle, pos)) != std::string::npos) {
            const bool left_ok = pos == 0 ||
                (!std::isalnum(static_cast<unsigned char>(text[pos - 1])) && text[pos - 1] != '_');
            const std::size_t after = pos + needle.size();
            const bool right_ok = after == text.size() ||
                (!std::isalnum(static_cast<unsigned char>(text[after])) && text[after] != '_');
            if (left_ok && right_ok) {
                text.replace(pos, needle.size(), repl);
                pos += repl.size();
            } else {
                pos += needle.size();
            }
        }
        return text;
    };

    Program probe_program = program_;
    std::vector<std::string> witness_names(tps.size());
    std::vector<bool> is_quantity(tps.size(), false);
    std::vector<std::string> unbounded_tps;
    std::vector<std::pair<std::string, std::string>> display_subs;

    for (std::size_t k = 0; k < tps.size(); ++k) {
        const auto& bound = k < bounds.size() ? bounds[k] : std::nullopt;
        if (!bound) {
            unbounded_tps.push_back(tps[k].name);
            continue;
        }
        if (bound->name == "Quantity") {
            is_quantity[k] = true;
            continue;
        }
        const std::string ckey = resolve_concept_key(orig_fn.pos.file, bound->name, bound->pos);
        const auto cit = analysis_.concepts.find(ckey);
        if (cit == analysis_.concepts.end()) return std::nullopt;
        const ConceptDecl& cdecl = *cit->second;

        const std::string wname = "__salus_cw_" + std::to_string(k);
        witness_names[k] = wname;

        Structure ws;
        ws.pos = orig_fn.pos;
        ws.name = wname;
        ws.exported = true;
        probe_program.structures.push_back(std::move(ws));

        ImplDecl wimpl;
        wimpl.pos = orig_fn.pos;
        wimpl.concept_name = bound->name;
        wimpl.concept_pos = bound->pos;
        wimpl.target_type = wname;
        wimpl.target_pos = orig_fn.pos;

        std::unordered_map<std::string, std::string> self_subs;
        self_subs.emplace("Self", wname);
        for (const FieldName& assoc : cdecl.associated_types) {
            const std::string aname = "__salus_ca_" + std::to_string(k) + "_" + assoc.name;
            Structure as;
            as.pos = orig_fn.pos;
            as.name = aname;
            as.exported = true;
            probe_program.structures.push_back(std::move(as));
            wimpl.associated_types.emplace_back(FieldName{orig_fn.pos, assoc.name}, TypeExpr::named(orig_fn.pos, aname));
            self_subs.emplace("Self::" + assoc.name, aname);
            display_subs.emplace_back(aname, tps[k].name + "::" + assoc.name);
        }
        display_subs.emplace_back(wname, tps[k].name);

        auto subst_type = [&](auto& self, const TypeExpr& ref) -> TypeExpr {
            using K = TypeExpr::Kind;
            switch (ref.kind) {
            case K::Empty:
            case K::Unit:
            case K::Quantity:
                return ref;
            case K::Named: {
                if (const auto it = self_subs.find(ref.base); it != self_subs.end()) {
                    return TypeExpr::named(ref.pos, it->second);
                }
                return ref;
            }
            case K::Ref:
                return TypeExpr::ref(ref.pos, self(self, *ref.inner), ref.is_mut);
            case K::Slice:
                return TypeExpr::slice(ref.pos, self(self, *ref.inner), ref.is_mut);
            case K::RawPtr:
                return TypeExpr::raw_ptr(ref.pos, self(self, *ref.inner), ref.is_mut);
            case K::Array:
                return TypeExpr::array(ref.pos, self(self, *ref.inner), ref.array_length);
            case K::Optional:
                return TypeExpr::optional(ref.pos, self(self, *ref.inner));
            case K::Tuple: {
                std::vector<TypeExpr> args;
                args.reserve(ref.args.size());
                for (const auto& a : ref.args) args.push_back(self(self, a));
                return TypeExpr::tuple(ref.pos, std::move(args));
            }
            case K::FnPtr: {
                std::vector<TypeExpr> args;
                args.reserve(ref.args.size());
                for (const auto& a : ref.args) args.push_back(self(self, a));
                TypeExpr ret = ref.inner ? self(self, *ref.inner) : TypeExpr::unit_type(ref.pos);
                return TypeExpr::fn_ptr(ref.pos, std::move(args), std::move(ret));
            }
            case K::Generic: {
                std::string new_base = ref.base;
                if (const auto it = self_subs.find(ref.base); it != self_subs.end()) new_base = it->second;
                std::vector<TypeExpr> args;
                args.reserve(ref.args.size());
                for (const auto& a : ref.args) args.push_back(self(self, a));
                return TypeExpr::generic(ref.pos, std::move(new_base), std::move(args));
            }
            }
            return ref;
        };

        for (const ConceptMethod& req : cdecl.methods) {
            Function wm;
            wm.pos = orig_fn.pos;
            wm.name = wname + "::" + req.name;
            wm.associated_type = wname;
            wm.exported = true;
            wm.omitted_body = orig_fn.pos;
            if (!req.receiver.empty()) {
                TypeExpr recv_type = TypeExpr::named(orig_fn.pos, wname);
                if (req.receiver == "&self") recv_type = TypeExpr::ref(orig_fn.pos, std::move(recv_type), false);
                else if (req.receiver == "&mut self") recv_type = TypeExpr::ref(orig_fn.pos, std::move(recv_type), true);
                wm.params.push_back(Parameter{orig_fn.pos, "self", std::move(recv_type)});
            }
            for (const Parameter& p : req.params) {
                Parameter wp = p;
                wp.type = subst_type(subst_type, wp.type);
                wm.params.push_back(std::move(wp));
            }
            wm.result = subst_type(subst_type, req.result);
            probe_program.functions.push_back(std::move(wm));
            wimpl.method_names.push_back(req.name);
            wimpl.method_positions.push_back(orig_fn.pos);
        }
        probe_program.impls.push_back(std::move(wimpl));
    }

    const Function& probe_fn = probe_program.functions[fn_index];
    Analysis scratch;
    Checker checker(probe_program, scratch, marker_identities_, compiled_cell_);
    checker.doc_omissions_ = doc_omissions_;
    checker.concept_probe_ = true;
    checker.concept_probe_file_ = probe_fn.pos.file;
    checker.probe_root_ = &probe_fn;

    try {
        checker.collect_declarations();
        std::vector<Type> probe_args;
        probe_args.reserve(tps.size());
        for (std::size_t k = 0; k < tps.size(); ++k) {
            if (!witness_names[k].empty()) {
                probe_args.push_back(checker.resolve_type(TypeExpr::named(probe_fn.pos, witness_names[k])));
            } else if (is_quantity[k]) {
                Unit q_unit;
                const std::string qsym = "__salus_q_" + std::to_string(k);
                q_unit.symbols.emplace(qsym, 1);
                display_subs.emplace_back(qsym, tps[k].name);
                probe_args.push_back(number_type(std::move(q_unit), true));
            } else {
                probe_args.push_back(simple_type(Kind::Int32));
            }
        }
        checker.specialize_method(probe_fn, std::move(probe_args), probe_fn.pos, true);
        return std::nullopt;
    } catch (Diagnostic diagnostic) {
        if (checker.probe_foreign_failure_ || checker.top_level_origin()) return std::nullopt;
        if (!unbounded_tps.empty()) {
            DefinitionTaint utaint;
            for (const auto& name : unbounded_tps) utaint.names.insert(name);
            for (const auto& parameter : orig_fn.params) {
                Mentions type;
                mention_type_expr(parameter.type, type);
                if (touches(type, utaint.names)) utaint.names.insert(parameter.name);
            }
            Mentions res;
            mention_type_expr(orig_fn.result, res);
            utaint.result = touches(res, utaint.names) || res.names.contains("_");
            for (const auto& statement : orig_fn.body) {
                Mentions m;
                mention_statement(statement, m);
                const bool tainted = m.type_argument || (utaint.result && m.returns) || touches(m, utaint.names);
                utaint.statements.push_back(tainted);
                if (tainted) utaint.names.insert(m.names.begin(), m.names.end());
            }
            if (checker.probe_phase_ == ProbePhase::Statements &&
                checker.probe_statement_ < orig_fn.body.size() &&
                utaint.statements[checker.probe_statement_]) {
                return std::nullopt;
            }
            if (checker.probe_phase_ == ProbePhase::Before || checker.probe_phase_ == ProbePhase::Moves) {
                return std::nullopt;
            }
            if (checker.probe_phase_ == ProbePhase::AfterStatements &&
                (utaint.result || std::ranges::any_of(utaint.statements, std::identity{}))) {
                return std::nullopt;
            }
        }
        std::ranges::sort(display_subs, [](const auto& a, const auto& b) {
            return a.first.size() > b.first.size();
        });
        for (const auto& [internal_name, user_name] : display_subs) {
            diagnostic.message = replace_ident(std::move(diagnostic.message), internal_name, user_name);
        }
        return diagnostic;
    }
}

std::optional<Checker::AsyncMemberDiagnostic> Checker::async_missing_member(const Expr& e, const Type& receiver) const {
    const Type& recv_val = receiver.referent();
    if (e.kind == Expr::Kind::Field) {
        if (recv_val.kind != Kind::Struct) return std::nullopt;
        const auto& structure = *recv_val.structure;
        const bool numbered = !e.text.empty() && is_integer_literal(e.text);
        if (numbered && !structure.is_tuple())
            return AsyncMemberDiagnostic{e.pos, "E_TYPE", "a numbered field needs a tuple, got " + type_text(receiver)};
        if (structure.field_indices.contains(field_key(e.text))) return std::nullopt;
        if (structure.decl->omitted_body)
            return AsyncMemberDiagnostic{e.pos, "E_DOC_FRAGMENT",
                "field `" + e.text + "` of struct `" + spelled(structure, e.pos.file) +
                "` needs its omitted declaration. Declare the field or mark the document example as a fragment"};
        return AsyncMemberDiagnostic{e.pos, "E_NAME",
            "`" + spelled(structure, e.pos.file) + "` has no field `" + e.text + "`"};
    }
    if (e.kind != Expr::Kind::Method) return std::nullopt;
    if (recv_val.kind == Kind::TaskScope || recv_val.kind == Kind::Never || is_protected(receiver))
        return std::nullopt;
    const std::string& name = e.text;
    if (is_arc(receiver) && name == "clone" && !e.method_type_argument) return std::nullopt;
    if (receiver_method(arc_receiver_type(receiver), name)) return std::nullopt;
    if (e.method_type_argument && (recv_val.kind == Kind::Int32 || recv_val.kind == Kind::Int64) &&
        recv_val.quantity && (name == "checked_convert" || name == "round_convert"))
        return std::nullopt;
    if (e.method_type_argument)
        return AsyncMemberDiagnostic{e.pos, "E_NAME", type_text(receiver) + " has no generic method `." + name + "()`"};
    const Type arc_recv = arc_receiver_type(receiver);
    if ((recv_val.kind == Kind::Number && (name == "min" || name == "max" || name == "is_nan" || name == "is_finite")) ||
        (name == "checked_div" &&
         (recv_val.kind == Kind::Number || recv_val.kind == Kind::Float32 ||
          recv_val.kind == Kind::Int8 || recv_val.kind == Kind::Int16 ||
          recv_val.kind == Kind::Int32 || recv_val.kind == Kind::Int64 ||
          recv_val.kind == Kind::UInt8 || recv_val.kind == Kind::UInt16 ||
          recv_val.kind == Kind::UInt32 || recv_val.kind == Kind::UInt64 ||
          recv_val.kind == Kind::USize)) ||
        (recv_val.kind == Kind::Struct && recv_val.structure->is_vector() &&
         (name == "len" || name == "push" || name == "remove" || name == "swap_remove" ||
          name == "retain" || name == "map" || name == "filter" || name == "clone")) ||
        (is_option(receiver) &&
         (name == "map" || name == "and_then" || name == "unwrap_or" || name == "is_some" || name == "is_none" ||
          name == "clone")) ||
        (is_checked_result(receiver) &&
         (name == "map" || name == "map_or" || name == "map_err" || name == "and_then" || name == "unwrap_or" ||
          name == "is_ok" || name == "is_err")) ||
        (recv_val.kind == Kind::Channel && (name == "send" || name == "recv")) ||
        (recv_val.kind == Kind::Atomic && (name == "load" || name == "store")) ||
        (recv_val.kind == Kind::Cell &&
         (name == "get" || name == "set" || name == "replace" ||
          (!receiver.is_cell_ref() && name == "into_inner"))) ||
        ((arc_recv.kind == Kind::Struct &&
         ((arc_recv.structure->sync_kind() == SyncKind::Mutex &&
           (name == "lock" || name == "try_lock" || name == "is_poisoned" || name == "clear_poison" ||
            (!is_arc(receiver) && name == "into_inner"))) ||
          (arc_recv.structure->sync_kind() == SyncKind::RwLock &&
           (name == "read" || name == "try_read" || name == "write" || name == "try_write" ||
            name == "is_poisoned" || name == "clear_poison" || (!is_arc(receiver) && name == "into_inner"))) ||
          ((arc_recv.structure->sync_kind() == SyncKind::MutexGuard ||
            arc_recv.structure->sync_kind() == SyncKind::RwLockWriteGuard) &&
           (name == "get" || name == "set" || name == "replace")) ||
          (arc_recv.structure->sync_kind() == SyncKind::RwLockReadGuard &&
           name == "get"))) ||
         (recv_val.kind == Kind::Slice && Checker::is_slice_method_name(name))) ||
        receiver.is_cell_ref())
        return std::nullopt;
    if (receiver.is_borrowed_value())
        return AsyncMemberDiagnostic{e.pos, "E_NAME", type_text(receiver) + " has no shared method `." + name + "()`"};
    if (program_.doc_prelude && recv_val.kind == Kind::Struct &&
        recv_val.structure->decl->pos.file == *program_.doc_prelude) {
        const auto* doc_member = modules::selected_member(program_.modules, e.pos.file, name);
        if (doc_member && doc_member->kind == LinkedExport::Kind::Function && doc_member->owner == *program_.doc_prelude)
            return std::nullopt;
    }
    if (name == "clone" || name == "into" || (name == "len" && recv_val.kind == Kind::Array) ||
        (name == "distance" && recv_val.kind == Kind::Point))
        return std::nullopt;
    return AsyncMemberDiagnostic{e.pos, "E_NAME", type_text(receiver) + " has no method `." + name + "()`"};
}

std::vector<Checker::CaptureUse> Checker::closure_free_names(const Expr& closure, const Scope& outer,
                                               std::vector<AsyncMemberDiagnostic>* unresolved) {
    std::vector<CaptureUse> names;
    std::unordered_map<std::string, std::size_t> seen;
    struct LocalNames {
        std::unordered_set<std::string> values;
        std::unordered_set<std::string> functions;
    };
    std::vector<LocalNames> locals(1);
    for (const auto& param : closure.params) locals.back().values.insert(param.name);
    const auto bind_pattern = [&](const auto& self, const Pattern& pattern) -> void {
        if (pattern.kind == Pattern::Kind::Binding) locals.back().values.insert(pattern.path);
        for (const auto& field : pattern.fields) self(self, field.pattern);
    };
    const auto is_local_value = [&](const std::string& name) {
        return std::any_of(locals.begin(), locals.end(), [&](const auto& scope_names) {
            return scope_names.values.contains(name);
        });
    };
    const auto place_type = [&](const auto& self, const Expr& e) -> const Type* {
        if (e.kind == Expr::Kind::Name) return is_local_value(e.text) ? nullptr : outer.find(e.text);
        if (e.kind != Expr::Kind::Field && e.kind != Expr::Kind::Index) return nullptr;
        const Type* base = self(self, e.args.front());
        if (!base) return nullptr;
        const Type& base_val = base->referent();
        if (e.kind == Expr::Kind::Index) return base_val.element.get();
        if (base_val.kind != Kind::Struct) return nullptr;
        const auto field = base_val.structure->field_indices.find(field_key(e.text));
        return field == base_val.structure->field_indices.end() ? nullptr : &base_val.structure->fields[field->second];
    };
    std::function<void(const Expr&, bool)> expression;
    bool inside_future = closure.kind == Expr::Kind::AsyncMove;
    const auto statements = [&](const std::vector<Statement>& block) {
        for (const auto& st : block) {
            for (const auto& value : st.values) expression(value, false);
            if (st.kind == Statement::Kind::Let) locals.back().values.insert(st.name);
            if (st.kind == Statement::Kind::LetElse)
                bind_pattern(bind_pattern, st.patterns.front());
            if (st.kind == Statement::Kind::LocalFunction)
                locals.back().functions.insert(st.function->name);
        }
    };
    expression = [&](const Expr& e, bool borrowed) {
        if (e.kind == Expr::Kind::MoveClosure || e.kind == Expr::Kind::Closure || e.closure_invocation) {
            if (!inside_future)
                fail(e.pos, "E_TYPE", e.kind == Expr::Kind::MoveClosure && closure.kind == Expr::Kind::MoveClosure
                     ? "a move closure cannot be nested inside another move closure"
                     : "a closure cannot be nested inside another closure");
            for (const auto& arg : e.args) expression(arg, false);
            locals.emplace_back();
            for (const auto& param : e.params) locals.back().values.insert(param.name);
            statements(e.body);
            locals.pop_back();
            return;
        }
        if (const auto* captured = outer.find(e.text);
            captured && (e.kind == Expr::Kind::Name ||
                         (e.kind == Expr::Kind::Call && captured->referent().kind == Kind::Closure)) &&
            std::none_of(locals.begin(), locals.end(), [&](const auto& names) {
                return names.values.contains(e.text) ||
                       (e.kind == Expr::Kind::Call && names.functions.contains(e.text));
            })) {
            const bool borrows = closure.closure_async && (borrowed || borrowed_async_capture(*captured));
            const auto [entry, inserted] = seen.emplace(e.text, names.size());
            if (inserted) names.push_back({{e.pos, e.text}, borrows});
            else names[entry->second].borrows &= borrows;
        }
        for (std::size_t i = 0; i < e.args.size(); ++i) {
            bool borrow_arg = false;
            if (closure.closure_async) {
                borrow_arg = e.kind == Expr::Kind::Format ||
                    (e.kind == Expr::Kind::Binary && is_comparison(e.text)) ||
                    (e.kind == Expr::Kind::Call && borrows_call_arguments(e));
                if (e.update_base && i + 1 == e.args.size()) {
                    if (const Type* base = place_type(place_type, e.args[i])) {
                        const Type& base_val = base->referent();
                        if (base_val.kind == Kind::Struct) {
                            const auto& structure = *base_val.structure;
                            borrow_arg = true;
                            for (std::size_t field = 0; field < structure.fields.size(); ++field) {
                                if (is_owned(structure.fields[field]) &&
                                    std::ranges::find(e.fields, structure.decl->fields[field].name, &FieldName::name) == e.fields.end()) {
                                    borrow_arg = false;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
            if (closure.closure_async && i == 0) {
                if (unresolved && (e.kind == Expr::Kind::Field || e.kind == Expr::Kind::Method)) {
                    if (const Type* receiver = place_type(place_type, e.args.front())) {
                        if (auto missing = async_missing_member(e, *receiver)) {
                            unresolved->push_back(std::move(*missing));
                            continue;
                        }
                    }
                }
                borrow_arg |= (e.kind == Expr::Kind::Unary && (e.text == "&" || e.text == "&mut")) || e.kind == Expr::Kind::Assign;
                if (e.kind == Expr::Kind::Field || e.kind == Expr::Kind::Index) {
                    const Type* selected = place_type(place_type, e);
                    borrow_arg = borrowed || (selected && !is_owned(*selected));
                } else if (e.kind == Expr::Kind::Method) {
                    if (const Type* receiver = place_type(place_type, e.args.front())) {
                        const Type& recv_val = receiver->referent();
                        const auto* method = receiver_method(arc_receiver_type(recv_val), e.text);
                        borrow_arg = method ? method->borrowed_receiver() :
                            (is_arc(recv_val) && e.text == "clone") ||
                            (recv_val.kind == Kind::Phi && e.text == "clone") ||
                            (recv_val.kind == Kind::PatientId && e.text == "clone") ||
                            (recv_val.kind == Kind::Text && e.text == "clone") ||
                            (recv_val.kind == Kind::Cell && (e.text == "get" || e.text == "set")) ||
                            (recv_val.kind == Kind::Array && e.text == "len") ||
                            (recv_val.kind == Kind::Slice && Checker::is_slice_method_name(e.text)) ||
                            (recv_val.kind == Kind::Struct && recv_val.structure->is_vector() &&
                             (e.text == "len" || e.text == "push" || e.text == "remove" || e.text == "retain" ||
                              e.text == "map" || e.text == "filter" || e.text == "clone")) ||
                            (is_option(recv_val) &&
                             (e.text == "map" || e.text == "is_some" || e.text == "is_none" || e.text == "clone")) ||
                            (is_checked_result(recv_val) &&
                             (e.text == "map" ||
                              (e.text == "map_or" &&
                               !is_owned(result_success_type(*recv_val.structure))) ||
                              e.text == "is_ok" || e.text == "is_err"));
                    }
                }
            }
            const auto arm = std::find_if(e.arms.begin(), e.arms.end(), [&](const MatchArm& arm) {
                return arm.value == i || arm.guard == i;
            });
            const bool task_binder = (e.kind == Expr::Kind::Scope || e.kind == Expr::Kind::Timeout) &&
                i + 1 == e.args.size();
            if (task_binder || arm != e.arms.end()) {
                locals.emplace_back();
                if (task_binder) locals.back().values.insert(e.text);
                else bind_pattern(bind_pattern, arm->patterns.front());
                expression(e.args[i], borrow_arg);
                locals.pop_back();
            } else {
                expression(e.args[i], borrow_arg);
            }
        }
        if (!e.body.empty()) {
            locals.emplace_back();
            const bool previous = std::exchange(inside_future, inside_future || e.kind == Expr::Kind::AsyncMove);
            statements(e.body);
            inside_future = previous;
            locals.pop_back();
        }
    };
    statements(closure.body);
    return names;
}

void Checker::add_closure_capture(ClosureCaptureContext& context, Signature& signature, const FieldName& use) {
    if (!context.moving)
        fail(use.pos, "E_BORROW", "a non-capturing closure cannot capture `" + use.name +
            "`; pass it as a parameter");
    const auto& source_binding = *context.outer.find(use.name);
    Type source = resolve_type_vars(source_binding);
    const bool future = context.future_parent != nullptr;
    if (future && (!source.text_loans.empty() || source.is_borrowed() ||
                   source.kind == Kind::TaskScope || borrowed_live_capture(source_binding, *context.future_parent)))
        fail(context.closure.body.pos, "E_BORROW", "an async move block cannot capture a borrow of `" + use.name + "`");
    require_storable_text(source, use.pos);
    if (!future && source.is_borrowed_value() && source.referent().kind == Kind::Struct)
        fail(use.pos, "E_BORROW", "a move closure must own its captured structure");
    if (!future && source.is_numeric_var() && !source.quantity &&
        infer_ctx_ && !infer_ctx_->vars[find_var(source.infer_var)].float_var &&
        allows_infer_kind(infer_ctx_->vars[find_var(source.infer_var)], Kind::Int32)) {
        if (try_unify(simple_type(Kind::Int32), source, use.pos)) {
            source = resolve_type_vars(source);
        }
    }
    const bool owned = future ? is_owned(source) : source.kind == Kind::Cell || source.kind == Kind::Struct;
    if (future && !storable_option_payload(source))
        fail(context.closure.body.pos, "E_TYPE", "an async move block cannot capture " + display_type(source));
    if (!future && !owned && source.kind != Kind::Int32 && source.kind != Kind::Bool)
        fail(use.pos, "E_TYPE", "a move closure cannot capture " + display_type(source) +
             "; supported captures are owned Cell<i32>, Arc<T>, i32, bool and owned structures");
    read_binding(source_binding);
    const bool borrowed_cell = source.kind == Kind::Cell && !future;
    Type param = borrowed_cell ? cell_ref_type(cell_element(source)) : static_cast<const Type&>(source);
    if (!future && is_arc(source)) {
        if (source.is_borrowed_value())
            fail(use.pos, "E_BORROW", "a move closure must own its captured Arc handle");
        param = ref_type(std::move(param), Mutability::Shared);
    }
    auto& closure = context.closure;
    const auto insertion = closure.captures.size();
    closure.captures.push_back({use.name, owned});
    closure.body.params.insert(closure.body.params.begin() + insertion,
                               Parameter{use.pos, use.name, type_expr_from_type(param, use.pos)});
    signature.params.insert(signature.params.begin() + insertion, param);
    if (!future) {
        closure.environment.info.fields.push_back(source);
        closure.environment.declaration.fields.push_back(
            Parameter{use.pos, use.name, type_expr_from_type(source, use.pos)});
    }
    // 이동한 값의 제자리 변경은 바깥 이름을 바꾸지 않는다. 배타성은 새 클로저의 var에서 얻는다.
    const bool mutable_capture = !future && source.kind == Kind::Struct && !is_arc(source);
    auto& local = context.locals.locals.emplace(use.name, BindingType(param, mutable_capture)).first->second;
    local.closure_capture = !future;
    local.captured_cell = borrowed_cell;
}

void Checker::capture_contextual_none(ClosureCaptureContext& context, const FieldName& use) {
    if (!context.outer.find(use.name) && context.enclosing) capture_contextual_none(*context.enclosing, use);
    const auto* outer = context.outer.find(use.name);
    if (!outer || context.locals.find(use.name)) return;
    const auto& function = context.closure.body;
    if (function.is_async && !context.future_parent) {
        const bool borrows = outer->is_borrowed() || !outer->text_loans.empty() ||
            !is_owned(*outer) || borrowed_live_capture(*outer, function);
        reject_async_capture(function.pos, use.name, borrows);
    }
    add_closure_capture(context, analysis_.signatures.at(&function), use);
}

void Checker::start_future_result(const Type& error, Position at) {
    const Function& fn = *current_function_;
    auto& signature = analysis_.signatures.at(&fn);
    if (!fn.owned_future_body || signature.result.kind != Kind::Never) return;
    auto& result = analysis_.inferred_results.try_emplace(&fn, "Result<_>",
        std::vector<std::pair<std::string, std::vector<Type>>>{{"Ok", {}}, {"Err", {error}}},
        ResultMeta::Mode::Inferred).first->second;
    result.decl.pos = at;
    result.info.protected_fields = is_protected(error);
    if (const auto* drops = destructors_of(error)) result.info.destructors = *drops;
    signature.result = struct_type(result.info);
}

Type Checker::check_future_return(const Expr& e, const Scope& scope, bool tail) {
    const Function& fn = *current_function_;
    auto& signature = analysis_.signatures.at(&fn);
    if (signature.result.kind == Kind::Never && needs_result_context(e, result_shadowing(scope, e.pos)))
        start_future_result(checked_error_type(), e.pos);
    const Type returned = signature.result.kind == Kind::Never
        ? check_expr(e, scope) : check_expected(e, scope, signature.result);
    if (returned.kind == Kind::Never) return returned;
    if (signature.result.kind == Kind::Never) {
        reject_local_text_escape(returned, 0, e.pos);
        signature.result = returned;
    } else if (!(tail && returned.kind == Kind::Void &&
                 (is_unit_result(signature.result) || unresolved_result(signature.result)))) {
        require_function_result(fn, signature, returned, e.pos);
    }
    return returned;
}

Type Checker::check_async_move(const Expr& e, const Scope& outer) {
    if (current_function_->parameter_default || in_cell_)
        fail(e.pos, "E_TYPE", "an async move block requires a function body");
    if (checking_cell_) has_cell_specializations_ = true;
    auto& closure = *analysis_.closures.emplace_back(std::make_unique<ClosureInfo>());
    auto& fn = closure.body;
    fn.pos = e.pos;
    fn.name = "<async-move@" + position_text(e.pos) + ">";
    fn.result = TypeExpr::named(e.pos, "void");
    fn.is_async = fn.local = fn.owned_future_body = true;
    fn.is_test_only = in_test_only_function();
    fn.body = e.body;
    Signature signature;
    signature.result = simple_type(Kind::Never); // 아직 반환형을 결정하지 않았다.
    Scope captured;
    Scope locals{&captured, {}};
    ClosureCaptureContext captures{closure, outer, captured, true, current_function_, closure_captures_};
    for (const auto& use : closure_free_names(e, outer))
        add_closure_capture(captures, signature, use.use);
    auto& checked = analysis_.signatures.emplace(&fn, std::move(signature)).first->second;
    {
        FunctionBodyContext boundary(*this, fn, true);
        closure_captures_ = &captures;
        const Type body = check_statements(fn.body, locals, true);
        if (checked.result.kind == Kind::Never) checked.result = void_type();
        if (unresolved_result(checked.result)) finish_result(void_type(), e.pos);
        if (body.kind == Kind::Void && checked.result.kind != Kind::Void && !is_unit_result(checked.result))
            fail(e.pos, "E_TYPE", "the async move block can reach its end without a result");
        for (const auto& param : checked.params) note_drops(param, fn.pos);
        check_moves(fn, move_queries());
    }
    auto& storage = closure.future.emplace();
    closure.future_result = checked.result;
    storage.declaration.pos = e.pos;
    storage.declaration.name = fn.name;
    storage.declaration.fields = fn.params;
    storage.info.decl = &storage.declaration;
    storage.info.state = StructInfo::State::Ready;
    storage.info.meta = OwnedFutureMeta{&closure};
    storage.info.fields = checked.params;
    for (const auto& param : checked.params) {
        storage.info.protected_fields |= is_protected(param);
        const auto& leaf = leaf_type(param);
        storage.info.depth = std::max(storage.info.depth, param.rank + 1 +
            (leaf.kind == Kind::Struct ? leaf.structure->depth : 0));
        if (const auto* drops = destructors_of(param))
            storage.info.destructors.insert(storage.info.destructors.end(), drops->begin(), drops->end());
    }
    if (storage.info.depth > max_array_rank)
        fail(e.pos, "E_TYPE", "async move capture storage is nested too deeply");
    note_drops(struct_type(storage.info), e.pos);
    if (infer_ctx_) {
        infer_ctx_->recorded_closures.push_back(&closure);
        infer_ctx_->recorded_future_structs.push_back(&storage.info);
    }
    ExprInfo info;
    info.type = struct_type(storage.info);
    info.closure = &closure;
    return record(e, std::move(info));
}

const ClosureInfo& Checker::check_closure(const Expr& e, const Scope& outer,
                                          const Type* retain_element, const Type* phi_map_input, bool phi_pure,
                                          const Type* second_input,
                                          const std::vector<Type>* expected_params,
                                          const Type* expected_result) {
    reject_omitted_closure(e);
    const bool moving = e.kind == Expr::Kind::MoveClosure;
    if (current_function_->parameter_default)
        fail(e.pos, "E_TYPE", moving ? "a parameter default expression cannot define a move closure"
                                    : "a parameter default expression cannot define a closure");
    if (in_cell_) fail(e.pos, "E_TYPE", "a closure requires a function body");
    if (e.closure_async) check_async_captures(e, outer);
    if (e.closure_invocation)
        require_arity(e, "closure", e.params.size(), e.args.size());
    if (checking_cell_) has_cell_specializations_ = true;
    auto& closure = *analysis_.closures.emplace_back(std::make_unique<ClosureInfo>());
    auto& fn = closure.body;
    fn.pos = e.pos;
    fn.result = retain_element ? TypeExpr::named(e.pos, "bool") :
        e.closure_result.empty() ? TypeExpr::unit_type(e.pos) : e.closure_result;
    fn.name = std::string(moving ? "<move@" : e.closure_async ? "<async-closure@" : "<closure@") +
              std::to_string(e.pos.line) + ":" + std::to_string(e.pos.column) + ">";
    closure.environment.declaration.pos = e.pos;
    closure.environment.declaration.name = fn.name;
    closure.environment.info.decl = &closure.environment.declaration;
    closure.environment.info.state = StructInfo::State::Ready;
    fn.local = !moving;
    fn.is_async = e.closure_async;
    fn.is_test_only = in_test_only_function();
    fn.annotated_move_closure = moving && !e.closure_result.empty();
    fn.body = e.body;
    Signature signature;
    Scope captured;
    Scope scope{&captured, {}};
    ClosureCaptureContext capture_context{closure, outer, captured, moving};
    if (!e.closure_async)
        for (const auto& use : closure_free_names(e, outer))
            add_closure_capture(capture_context, signature, use.use);
    for (std::size_t i = 0; i < e.params.size(); ++i) {
        Parameter p = e.params[i];
        Type param;
        if (retain_element) {
            param = *retain_element;
            borrow_vector_element(param, {p.pos, p.name}, 0);
            if (!p.type.empty()) {
                Type annotated;
                if (param.is_borrowed_value() && p.type.is_shared_structure_param()) {
                    annotated = ref_type(resolve_type(*p.type.inner, p.type.pos), Mutability::Shared);
                } else {
                    annotated = resolve_type(p.type);
                }
                require_signature_type(param, annotated, p.type.pos, "Vec.retain predicate parameter");
            }
            p.type = type_expr_from_type(param, p.pos);
        } else if (phi_map_input) {
            param = (i == 1 && second_input) ? *second_input : *phi_map_input;
            if (!p.type.empty()) {
                Type annotated = resolve_type(p.type);
                require_signature_type(param, annotated, p.type.pos, "closure parameter");
            }
            p.type = type_expr_from_type(param, p.pos);
        } else if (p.type.empty()) {
            if (expected_params && i < expected_params->size()) {
                param = (*expected_params)[i];
                p.type = type_expr_from_type(param, p.pos);
            } else {
                if (!e.closure_invocation)
                    fail(p.pos, "E_TYPE", "closure parameter `" + p.name + "` needs a type annotation");
                if (e.closure_async && (cell_address(e.args[i]) || cell_alias(e.args[i], outer)))
                    fail(e.args[i].pos, "E_BORROW", "an async closure cannot take a borrowed parameter");
                param = check_expr(e.args[i], outer);
                if (!param.text_loans.empty())
                    fail(e.args[i].pos, "E_BORROW", "a borrowed string cannot be passed to a closure");
                if (param.kind == Kind::Never)
                    fail(p.pos, "E_TYPE", "cannot infer a closure parameter type from an argument that does not return");
                p.type = type_expr_from_type(param, p.pos);
            }
        } else {
            if (e.closure_async && (p.type.kind == TypeExpr::Kind::Ref || p.type.kind == TypeExpr::Kind::Slice))
                fail(p.type.pos, "E_BORROW", "an async closure cannot take a borrowed parameter");
            param = p.type.is_shared_cell_ref()
                ? cell_reference_type(p.type)
                : (p.type.kind == TypeExpr::Kind::Ref && !p.type.is_str_ref())
                    ? resolve_ref_target_type(p.type, p.type.pos, p.type.is_mut)
                    : resolve_type(p.type);
            if (expected_params && i < expected_params->size()) {
                require_signature_type((*expected_params)[i], param, p.type.pos, "closure parameter");
            }
        }
        if (e.closure_async && param.is_borrowed())
            fail(p.type.pos, "E_BORROW", "an async closure cannot take a borrowed parameter");
        if (leaf_type(param).kind == Kind::Closure)
            fail(p.type.pos, "E_TYPE", "a Fn callback may only be a direct parameter of a bounded method");
        if (param.kind == Kind::Void)
            fail(p.pos, "E_TYPE", "a closure parameter cannot have type void");
        if (captured.locals.contains(p.name))
            fail(p.pos, "E_NAME", "duplicate closure parameter `" + p.name + "`");
        auto [it, inserted] = scope.locals.emplace(p.name, BindingType(param, false, p.pos));
        if (!inserted)
            fail(p.pos, "E_NAME", "duplicate closure parameter `" + p.name + "`");
        it->second.param_borrow = param.is_borrowed_value();
        fn.params.push_back(p);
        signature.params.push_back(std::move(param));
    }
    auto& checked_signature = analysis_.signatures.emplace(&fn, std::move(signature)).first->second;
    {
        FunctionBodyContext boundary(*this, fn, true);
        if (phi_map_input && phi_pure) {
            closure.is_phi_map = true;
            in_phi_map_ = true;
            in_contract_ = true;
            predicate_outer_ = &outer;
        }
        closure_captures_ = &capture_context;
        for (std::size_t i = closure.captures.size(); i < fn.params.size(); ++i)
            if (!checked_signature.params[i].is_borrowed_value())
                note_drops(checked_signature.params[i], fn.params[i].pos);
        const bool annotated = retain_element || !e.closure_result.empty();
        const bool has_expected_result = annotated || expected_result != nullptr;
        if (retain_element) {
            checked_signature.result = simple_type(Kind::Bool);
            if (!e.closure_result.empty())
                require_signature_type(checked_signature.result, resolve_type(e.closure_result),
                                       e.closure_result.pos, "Vec.retain predicate result");
        } else if (annotated) {
            checked_signature.result = resolve_type(e.closure_result);
            if (leaf_type(checked_signature.result).kind == Kind::Closure)
                fail(e.closure_result.pos, "E_TYPE", "a Fn callback cannot be returned from a closure");
            if (checked_signature.result.is_borrowed_value())
                fail(e.closure_result.pos, "E_BORROW",
                     "a closure cannot return a borrowed reference or slice `" +
                         type_text(checked_signature.result) + "`; use a named function instead");
            if (expected_result)
                require_signature_type(*expected_result, checked_signature.result,
                                       e.closure_result.pos, "Fn callback return type");
        } else if (expected_result) {
            checked_signature.result = *expected_result;
            fn.result = type_expr_from_type(*expected_result, e.pos);
        }
        const Type result = check_statements(fn.body, scope, has_expected_result,
                                             has_expected_result ? &checked_signature.result : nullptr);
        if (has_expected_result) {
            if (result.kind == Kind::Void && checked_signature.result.kind != Kind::Void &&
                !is_unit_result(checked_signature.result))
                fail((retain_element || !annotated) ? e.pos : e.closure_result.pos, "E_TYPE",
                     "the closure can reach its end without a result");
        } else {
            checked_signature.result = result;
            if (result.is_borrowed_value())
                fail(e.pos, "E_BORROW",
                     "a closure cannot return a borrowed reference or slice `" +
                         display_type(result) + "`; use a named function instead");
            reject_local_text_escape(result, 0, e.pos);
        }
        if (uses_owned_ || !analysis_.structures.empty() || !closure.captures.empty()) {
            auto queries = move_queries();
            queries.parameter_access = [&](std::size_t i, CaptureAccess access) {
                if (i < closure.captures.size() && checked_signature.params[i].kind == Kind::Struct)
                    closure.access = std::max(closure.access, access);
            };
            check_moves(fn, queries);
        }
        if (phi_map_input && phi_pure && closure.access != CaptureAccess::Read) {
            fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot mutate or consume captures [CL-72]");
        }
        for (std::size_t i = 0; i < closure.captures.size(); ++i) {
            auto& capture = checked_signature.params[i];
            if (capture.kind != Kind::Struct) continue;
            if (closure.access == CaptureAccess::Consume)
                note_drops(capture, fn.params[i].pos);
            else
                capture = ref_type(std::move(capture), Mutability::Shared);
        }
    }
    if (infer_ctx_) infer_ctx_->recorded_closures.push_back(&closure);
    return closure;
}

Type Checker::check_fn_ptr_closure(const Expr& e, const Scope& outer, const Type& expect) {
    reject_omitted_closure(e);
    if (current_function_->parameter_default)
        fail(e.pos, "E_TYPE", "a parameter default expression cannot define a closure");
    if (in_cell_) fail(e.pos, "E_TYPE", "a closure requires a function body");
    if (e.kind == Expr::Kind::MoveClosure)
        fail(e.pos, "E_TYPE", "cannot coerce a `move` closure to `" + type_text(expect) + "`");
    if (e.closure_async)
        fail(e.pos, "E_TYPE", "cannot coerce an async closure to `" + type_text(expect) + "`");
    const auto free_uses = closure_free_names(e, outer);
    if (!free_uses.empty()) {
        fail(free_uses.front().use.pos, "E_TYPE",
             "capturing closure cannot convert to function pointer `" + type_text(expect) +
                 "`; remove captured local `" + free_uses.front().use.name + "`");
    }
    const auto& exp_sig = *expect.fn_sig;
    if (e.params.size() != exp_sig.params.size()) {
        fail(e.pos, "E_TYPE",
             "closure has " + std::to_string(e.params.size()) + " parameter(s), expected " +
                 std::to_string(exp_sig.params.size()) + " for `" + type_text(expect) + "`");
    }
    if (checking_cell_) has_cell_specializations_ = true;
    auto& closure = *analysis_.closures.emplace_back(std::make_unique<ClosureInfo>());
    auto& fn = closure.body;
    fn.pos = e.pos;
    fn.name = "<fnptr@" + std::to_string(e.pos.line) + ":" + std::to_string(e.pos.column) + ">";
    fn.local = false;
    fn.is_async = false;
    fn.is_test_only = in_test_only_function();
    fn.body = e.body;
    closure.environment.declaration.pos = e.pos;
    closure.environment.declaration.name = fn.name;
    closure.environment.info.decl = &closure.environment.declaration;
    closure.environment.info.state = StructInfo::State::Ready;
    Signature signature;
    Scope scope;
    for (std::size_t i = 0; i < e.params.size(); ++i) {
        Parameter p = e.params[i];
        const Type param = resolve_type_vars(exp_sig.params[i]);
        if (!p.type.empty()) {
            const Type annotated = p.type.kind == TypeExpr::Kind::Ref && !p.type.is_str_ref()
                ? resolve_ref_target_type(p.type, p.type.pos, p.type.is_mut)
                : resolve_type(p.type);
            require_signature_type(param, annotated, p.type.pos, "closure parameter");
        }
        p.type = type_expr_from_type(param, p.pos);
        auto [it, inserted] = scope.locals.emplace(p.name, BindingType(param, false, p.pos));
        if (!inserted) fail(p.pos, "E_NAME", "duplicate closure parameter `" + p.name + "`");
        it->second.param_borrow = param.is_borrowed_value();
        fn.params.push_back(std::move(p));
        signature.params.push_back(param);
    }
    const Type expected_r = resolve_type_vars(exp_sig.result);
    if (!e.closure_result.empty()) {
        const Type annotated_r = e.closure_result.kind == TypeExpr::Kind::Ref && !e.closure_result.is_str_ref()
            ? resolve_ref_target_type(e.closure_result, e.closure_result.pos, e.closure_result.is_mut)
            : resolve_type(e.closure_result);
        require_signature_type(expected_r, annotated_r, e.closure_result.pos, "closure return type");
    }
    fn.result = type_expr_from_type(expected_r, e.pos);
    signature.result = expected_r;
    auto& checked_signature = analysis_.signatures.emplace(&fn, std::move(signature)).first->second;
    {
        FunctionBodyContext boundary(*this, fn, true);
        for (std::size_t i = 0; i < fn.params.size(); ++i)
            if (!checked_signature.params[i].is_borrowed_value())
                note_drops(checked_signature.params[i], fn.params[i].pos);
        const bool expect_value = checked_signature.result.kind != Kind::Void;
        const Type result = check_statements(fn.body, scope, true, &checked_signature.result);
        if (expect_value && result.kind == Kind::Void && !is_unit_result(checked_signature.result))
            fail(e.pos, "E_TYPE", "the closure can reach its end without a result");
        if (uses_owned_ || !analysis_.structures.empty()) check_moves(fn, move_queries());
    }
    if (infer_ctx_) infer_ctx_->recorded_closures.push_back(&closure);
    ExprInfo info;
    info.type = fn_ptr_type(checked_signature.params, checked_signature.result);
    info.callee = &fn;
    return record(e, std::move(info));
}

Type Checker::check_callback_argument(const Expr& e, const Scope& scope, const Function* callee_decl) {
    const bool has_fn_bound = callee_decl && !callee_decl->fn_bound_args.empty();
    auto resolve_bound_signature = [&](std::size_t supplied_arity,
                                       std::vector<Type>& expected_params,
                                       std::optional<Type>& expected_ret) {
        if (!has_fn_bound) return;
        const auto resolve_bound_param = [&](const TypeExpr& te) -> Type {
            Type t = (te.kind == TypeExpr::Kind::Ref && !te.is_str_ref())
                ? (te.is_shared_cell_ref() ? cell_reference_type(te)
                                           : resolve_ref_target_type(te, te.pos, te.is_mut))
                : resolve_type(te);
            if (t.kind == Kind::Void)
                fail(te.pos, "E_TYPE", "a `Fn<...>` callback parameter cannot have type void");
            if (leaf_type(t).kind == Kind::Closure)
                fail(te.pos, "E_TYPE", "a Fn callback may only be a direct parameter of a bounded method");
            return t;
        };
        const TypeExpr& p0 = callee_decl->fn_bound_args[0];
        if (p0.kind == TypeExpr::Kind::Unit) {
            // 0-parameter callback: Fn<()> or Fn<(), R>
        } else if (p0.kind == TypeExpr::Kind::Tuple) {
            const bool has_ref_or_slice = std::ranges::any_of(p0.args, [](const TypeExpr& a) {
                return (a.kind == TypeExpr::Kind::Ref && !a.is_str_ref()) || a.kind == TypeExpr::Kind::Slice;
            });
            if (p0.args.empty()) {
                // 0 parameters
            } else if (supplied_arity == 1 && !has_ref_or_slice) {
                expected_params.push_back(resolve_type(p0));
            } else {
                for (const auto& elem : p0.args) expected_params.push_back(resolve_bound_param(elem));
            }
        } else {
            expected_params.push_back(resolve_bound_param(p0));
        }
        if (callee_decl->fn_bound_args.size() == 2) {
            const TypeExpr& r_expr = callee_decl->fn_bound_args[1];
            if ((r_expr.kind == TypeExpr::Kind::Ref && !r_expr.is_str_ref()) || r_expr.is_slice())
                fail(r_expr.pos, "E_BORROW", "a `Fn<...>` callback bound cannot require a borrowed return type");
            expected_ret = resolve_type(r_expr);
        }
    };
    auto check_closure_against_bound = [&](const ClosureInfo& ci,
                                           const std::vector<Type>& expected_params,
                                           const std::optional<Type>& expected_ret) {
        if (!has_fn_bound) return;
        const Signature& csig = analysis_.signatures.at(&ci.body);
        const std::size_t cap_n = ci.captures.size();
        const std::size_t actual_n = csig.params.size() - cap_n;
        if (actual_n != expected_params.size())
            fail(e.pos, "E_TYPE",
                 "closure has " + std::to_string(actual_n) + " parameter(s), expected " +
                     std::to_string(expected_params.size()) + " for `Fn<...>` bound");
        for (std::size_t k = 0; k < actual_n; ++k) {
            require_signature_type(expected_params[k], csig.params[cap_n + k], e.pos,
                                   "Fn callback parameter " + std::to_string(k + 1));
        }
        if (expected_ret) {
            require_signature_type(*expected_ret, csig.result, e.pos, "Fn callback return type");
        }
    };

    if (e.kind == Expr::Kind::Name) {
        capture_contextual_none(e, scope);
        if (const auto* bound = scope.find(e.text)) {
            const Type& bound_val = bound->referent();
            if (bound_val.kind == Kind::Closure && !bound_val.closure->body.is_async) {
                if (bound_val.closure->access != CaptureAccess::Read)
                    fail(e.pos, "E_TYPE", "a Fn callback must not mutate or consume its captures");
                if (has_fn_bound) {
                    const std::size_t supplied =
                        bound_val.closure->body.params.size() - bound_val.closure->captures.size();
                    std::vector<Type> expected_params;
                    std::optional<Type> expected_ret;
                    resolve_bound_signature(supplied, expected_params, expected_ret);
                    check_closure_against_bound(*bound_val.closure, expected_params, expected_ret);
                }
                analysis_.passed_callbacks.insert(bound_val.closure);
                return record(e, with_borrow(*bound, Mutability::Shared));
            }
        }
    }
    if ((e.kind == Expr::Kind::Closure || e.kind == Expr::Kind::MoveClosure) && !e.closure_async) {
        std::vector<Type> expected_params;
        std::optional<Type> expected_ret;
        if (has_fn_bound) {
            resolve_bound_signature(e.params.size(), expected_params, expected_ret);
            if (e.params.size() != expected_params.size())
                fail(e.pos, "E_TYPE",
                     "closure has " + std::to_string(e.params.size()) + " parameter(s), expected " +
                         std::to_string(expected_params.size()) + " for `Fn<...>` bound");
        }
        const auto previous = analysis_.exprs.find(&e);
        const bool fresh = previous == analysis_.exprs.end();
        Type type = fresh
            ? record_closure(e, check_closure(e, scope, nullptr, nullptr, true, nullptr,
                                              has_fn_bound ? &expected_params : nullptr,
                                              expected_ret ? &*expected_ret : nullptr))
            : previous->second.type;
        const Type& tv = type.referent();
        if (tv.closure->access != CaptureAccess::Read)
            fail(e.pos, "E_TYPE", "a Fn callback must not mutate or consume its captures");
        if (has_fn_bound && !fresh) {
            check_closure_against_bound(*tv.closure, expected_params, expected_ret);
        }
        analysis_.passed_callbacks.insert(tv.closure);
        if (fresh) {
            for (const auto& capture : tv.closure->captures)
                if (capture.owned) note_drops(*scope.find(capture.name), e.pos);
        }
        return with_borrow(std::move(type), Mutability::Shared);
    }
    fail(e.pos, "E_TYPE", "a Fn argument must be a reusable synchronous closure by name or literal");
}

void Checker::require_type_bound(const Function& declaration, std::size_t idx, const Type& arg, Position pos) const {
    const auto tps = declaration.all_type_parameters();
    const auto bounds = declaration.all_type_bounds();
    if (idx >= tps.size() || idx >= bounds.size() || !bounds[idx]) return;
    const FieldName& bound = *bounds[idx];
    if (bound.name == "Fn") return;
    if (bound.name == "Quantity") {
        if (!arg.quantity)
            fail(pos, "E_TYPE",
                 "type `" + type_text(arg) + "` does not satisfy `Quantity` bound for `" + tps[idx].name + "`");
        return;
    }
    const std::string concept_key = resolve_concept_key(declaration.pos.file, bound.name, bound.pos);
    const StructInfo* target = arg.kind == Kind::Struct ? arg.structure : nullptr;
    bool satisfied = target && analysis_.concept_impls.contains(std::pair{concept_key, target});
    if (!satisfied && target && target->type_argument) {
        const auto base_it =
            analysis_.structures.find(scoped_name(target->decl->pos.file, target->decl->name));
        if (base_it != analysis_.structures.end()) {
            if (const auto bit = analysis_.concept_impls.find(std::pair{concept_key, &base_it->second});
                bit != analysis_.concept_impls.end()) {
                std::vector<Type> dummy_matched;
                satisfied = match_impl_type_args(*bit->second, *target, dummy_matched);
            }
        }
    }
    if (!satisfied)
        fail(pos, "E_TYPE",
             "type `" + type_text(arg) + "` does not implement concept `" + bound.name + "`");
}


} // namespace salus::engine_detail
