#include "engine_checker.hpp"

namespace salus::engine_detail {

namespace {

bool contains_sync_guard(const Type& t, std::unordered_set<const StructInfo*>& seen) {
    if (is_sync_guard(t)) return true;
    if (t.element) return contains_sync_guard(*t.element, seen);
    if (t.kind == Kind::Struct && t.structure) {
        if (!seen.insert(t.structure).second) return false;
        if (const Type* vec_elem = t.structure->vector_element(); vec_elem && contains_sync_guard(*vec_elem, seen)) return true;
        for (const Type& f : t.structure->fields)
            if (contains_sync_guard(f, seen)) return true;
        for (const VariantInfo& v : t.structure->variants)
            for (const Type& f : v.fields)
                if (contains_sync_guard(f, seen)) return true;
    }
    return false;
}

} // namespace

MoveQueries Checker::move_queries() const {
    MoveQueries queries{
        [this](const Expr& expr) { return move_facts(expr); },
        [this](const Pattern& pattern) { return analysis_.pattern_variant(pattern) != nullptr; },
        [this](const Expr& update) {
            const auto& base = analysis_.exprs.at(&update.args.back()).type.referent();
            std::vector<MoveQueries::UpdateField> fields;
            if (base.kind == Kind::Struct) {
                for (const auto index : analysis_.exprs.at(&update).inherited_fields)
                    fields.push_back({base.structure->decl->fields.at(index).name,
                                      is_owned(base.structure->fields.at(index))});
            }
            return fields;
        },
    };
    queries.pattern_binding_holds_sync_guard = [this](const Pattern& root, std::string_view name) {
        const auto pit = analysis_.patterns.find(&root);
        if (pit == analysis_.patterns.end()) return false;
        for (const PatternBinding& b : pit->second.bindings) {
            if (b.name == name) {
                std::unordered_set<const StructInfo*> seen;
                return contains_sync_guard(b.type, seen);
            }
        }
        return false;
    };
    queries.pattern_view = [this](const Pattern& root, std::string_view name) {
        MoveQueries::PatternView view;
        const auto entry = analysis_.patterns.find(&root);
        if (entry == analysis_.patterns.end()) return view;
        for (const PatternBinding& b : entry->second.bindings) {
            if (b.name != name) continue;
            if (b.type.is_borrowed() && !b.type.is_str_ref()) view.kind = MoveQueries::PatternView::Kind::Reference;
            else if (!b.type.text_loans.empty()) view.kind = MoveQueries::PatternView::Kind::Text;
            for (const PatternStep& step : b.path) {
                if (!step.tuple) break;
                view.slots.push_back(std::to_string(step.field));
            }
            break;
        }
        return view;
    };
    queries.param_holds_sync_guard = [this](const Function& fn, std::size_t index) {
        const auto sit = analysis_.signatures.find(&fn);
        if (sit == analysis_.signatures.end() || index >= sit->second.params.size()) return false;
        std::unordered_set<const StructInfo*> seen;
        return contains_sync_guard(sit->second.params[index], seen);
    };
    queries.checked_binding = [this](const Statement& st) {
        const auto found = checked_vars_.find(&st);
        return found == checked_vars_.end() ? MoveQueries::CheckedValue::None : found->second;
    };
    return queries;
}

MoveFacts Checker::move_facts(const Expr& expr) const {
    if (expr.kind == Expr::Kind::Number) {
        const auto it = analysis_.exprs.find(&expr);
        return {false, false, false, it != analysis_.exprs.end() && it->second.pattern_exhaustive};
    }
    const auto& info = analysis_.exprs.at(&expr);
    const auto& t = info.type;
    std::optional<std::int64_t> iterations;
    if (t.kind == Kind::Array) iterations = t.length;
    if (t.kind == Kind::Range && expr.kind == Expr::Kind::Range &&
        !expr.range_open_start && !expr.range_open_end && expr.args.size() == 2) {
        const auto first = analysis_.exprs.at(&expr.args[0]).i32_literal;
        const auto end = analysis_.exprs.at(&expr.args[1]).i32_literal;
        if (first && end) iterations = I32Range::bounded(*first, *end, is_inclusive_range(expr.text)).count();
    }
    const bool writes_vector = info.method == Method::VecPush || info.method == Method::VecRemove ||
                               info.method == Method::VecSwapRemove ||
                               info.method == Method::VecRetain || info.method == Method::VecPop ||
                               info.method == Method::VecClear;
    const bool mutates_cell = (info.method == Method::CellSet || info.method == Method::CellReplace) &&
        !expr.args.empty() && analysis_.exprs.at(&expr.args.front()).type.kind == Kind::Cell;
    const bool mutates_guard_place = (info.method == Method::GuardSet || info.method == Method::GuardReplace) &&
        !expr.args.empty() &&
        (expr.args.front().kind == Expr::Kind::Name || expr.args.front().kind == Expr::Kind::Field ||
         expr.args.front().kind == Expr::Kind::Index);
    const bool acquires_lock_guard = !info.arc_receiver &&
        (info.method == Method::MutexLock || info.method == Method::MutexTryLock ||
         info.method == Method::RwLockRead || info.method == Method::RwLockTryRead ||
         info.method == Method::RwLockWrite || info.method == Method::RwLockTryWrite);
    std::unordered_set<const StructInfo*> guard_seen;
    const bool returns_sync_guard = contains_sync_guard(t, guard_seen);
    std::unordered_set<const StructInfo*> err_seen;
    const bool err_variant_lock_free =
        is_checked_result(t) && !contains_sync_guard(result_error_type(*t.struct_info()), err_seen);
    const Type& raw_val = t.referent();
    const bool has_destructor = raw_val.kind == Kind::Struct && raw_val.structure &&
                                raw_val.structure->decl->destructor.has_value();
    const Expr* inner_box_operand =
        (expr.kind == Expr::Kind::Unary && expr.text == "*" && !expr.args.empty()) ? &expr.args.front() : nullptr;
    const auto inner_box_it = inner_box_operand ? analysis_.exprs.find(inner_box_operand) : analysis_.exprs.end();
    const bool box_deref_move = inner_box_it != analysis_.exprs.end() &&
                                !inner_box_it->second.type.is_borrowed_value() &&
                                is_box(inner_box_it->second.type) && !is_copy_type(t);
    MoveFacts facts;
    facts.owned = is_owned(t);
    facts.has_destructor = has_destructor;
    facts.diverges = t.kind == Kind::Never;
    facts.pattern_exhaustive = info.pattern_exhaustive;
    facts.borrowed_args = &info.borrowed_args;
    facts.captures = (expr.kind == Expr::Kind::MoveClosure || expr.kind == Expr::Kind::AsyncMove)
        ? &info.closure->captures : nullptr;
    facts.assertion = info.builtin == Builtin::Assert;
    facts.shared_cell_reference = t.is_cell_ref();
    facts.holds_receiver = writes_vector || mutates_cell || mutates_guard_place;
    facts.iterations = iterations;
    facts.user_method = expr.kind == Expr::Kind::Method && info.callee != nullptr;
    facts.text_loans = &t.text_loans;
    facts.reads_text = info.builtin == Builtin::StringFrom || info.builtin == Builtin::TextField ||
                       info.builtin == Builtin::TextFieldCount || info.builtin == Builtin::TextByteLen ||
                       info.builtin == Builtin::TextContainsOnly ||
                       info.builtin == Builtin::TextTrim || info.builtin == Builtin::TextContains ||
                       info.builtin == Builtin::TextStartsWith || info.builtin == Builtin::TextEndsWith ||
                       info.builtin == Builtin::TextReplace ||
                       info.builtin == Builtin::TextSlice ||
                       info.builtin == Builtin::TextParseI32Ok || info.builtin == Builtin::TextParseI32 ||
                       info.builtin == Builtin::TextParseI64Ok || info.builtin == Builtin::TextParseI64 ||
                       info.builtin == Builtin::BoundedRangeFromStr ||
                       info.builtin == Builtin::PatientIdNew ||
                       info.builtin == Builtin::Println ||
                       info.builtin == Builtin::LogInfo || info.builtin == Builtin::TraceAudit;
    facts.borrow_kind = (t.is_borrowed_value() && !info.temp_array_slice) ? t.borrow_kind() : BorrowKind::None;
    facts.borrowed_receiver = info.callee && info.callee->borrowed_receiver();
    facts.writes_owned_receiver = writes_vector;
    facts.exclusive_receiver = info.callee && info.callee->mutable_receiver();
    facts.awaited_async_call = info.callee && info.callee->is_async;
    facts.constructs_variant = info.variant != nullptr;
    facts.propagates_error = info.propagation_result != nullptr;
    facts.compares_option = expr.kind == Expr::Kind::Binary && is_comparison(expr.text) && [&] {
        const Type& lhs_type = analysis_.exprs.at(&expr.args.front()).type;
        return is_option(lhs_type) || is_checked_result(lhs_type) || is_unit_enum(lhs_type);
    }();
    facts.constant_value = info.constant != nullptr;
    facts.closure_call = expr.kind == Expr::Kind::Call && info.closure ? info.closure->access : CaptureAccess::Read;
    facts.consumes_receiver =
        info.method == Method::OptionMap || info.method == Method::OptionUnwrapOr ||
        info.method == Method::OptionAndThen || info.method == Method::ResultMap ||
        (info.method == Method::ResultMapOr &&
         is_owned(result_success_type(*analysis_.exprs.at(&expr.args.front()).type.struct_info()))) ||
        info.method == Method::ResultUnwrapOr || info.method == Method::ResultAndThen ||
        info.method == Method::ResultMapErr ||
        info.method == Method::PhiReveal || info.method == Method::PhiMap ||
        info.method == Method::CellIntoInner || info.method == Method::MutexIntoInner ||
        info.method == Method::RwLockIntoInner;
    facts.forwards_mutable_borrow = info.forwards_mutable_borrow;
    facts.exclusive_structure_args = &info.exclusive_structure_args;
    facts.acquires_lock_guard = acquires_lock_guard;
    facts.returns_sync_guard = returns_sync_guard;
    facts.err_variant_lock_free = err_variant_lock_free;
    facts.is_slice = t.is_slice();
    facts.slice_from_raw_parts =
        info.builtin == Builtin::SliceFromRawParts || info.builtin == Builtin::SliceFromRawPartsMut;
    facts.is_box = is_box(t);
    facts.box_deref_move = box_deref_move;
    facts.scope_spawn = info.method == Method::Spawn;
    return facts;
}

void Checker::require_visible(const Type& type, Position at, const std::string& what) const {
    std::unordered_set<const StructInfo*> seen;
    auto check = [&](auto& self, const Type& cur) -> void {
        const Type& leaf = leaf_type(cur);
        if ((leaf.kind == Kind::Ref || leaf.kind == Kind::RawPtr || leaf.kind == Kind::Slice) && leaf.element) {
            self(self, *leaf.element);
            return;
        }
        if (is_checked_result(leaf)) {
            if (leaf.structure && !seen.insert(leaf.structure).second) return;
            self(self, result_success_type(*leaf.structure));
            self(self, result_error_type(*leaf.structure));
            return;
        }
        if (is_option(leaf)) {
            if (leaf.structure && !seen.insert(leaf.structure).second) return;
            self(self, option_payload(*leaf.structure));
            return;
        }
        const auto* structure = leaf.kind == Kind::Struct || leaf.kind == Kind::RangeValue ? leaf.structure : nullptr;
        if (structure && !seen.insert(structure).second) return;
        if (structure && structure->is_tuple()) {
            for (const Type& field : structure->fields) self(self, field);
            return;
        }
        if (const Type* vec_elem = structure ? structure->vector_element() : nullptr) {
            self(self, *vec_elem);
            return;
        }
        if (structure && (structure->is_arc() || structure->is_box())) {
            if (!structure->fields.empty()) self(self, structure->fields.front());
            return;
        }
        if (structure && structure->type_argument) {
            for (const auto& arg : structure->all_type_arguments()) self(self, arg);
        }
        if (leaf.kind == Kind::Point && leaf.frame.marker) {
            const CoordinateMarker& marker = *leaf.frame.marker;
            if (marker.local) {
                if (marker.file != at.file)
                    fail(at, "E_MODULE_PRIVATE",
                         what + " exposes the block-local coordinate marker `" + marker.name + "`");
                return;
            }
            structure = &analysis_.structures.at(scoped_name(marker.file, marker.name));
        }
        if (!structure) return;
        const Structure& decl = *structure->decl;
        if (decl.exported || decl.pos.file == at.file) return;
        const std::string category = (decl.range_type || decl.type_alias) ? "type" : decl.variants ? "enum" : "struct";
        fail(at, "E_MODULE_PRIVATE",
             what + " exposes `" + type_text(type) + "`, whose " + category +
                 " is private to its module; the module must declare `export " + category + " " +
                 decl.name + "` or keep such values inside the module");
    };
    check(check, type);
}

void Checker::require_exported_alias_target_visible(const Type& type, Position at, const std::string& alias_name) const {
    std::unordered_set<const StructInfo*> seen;
    auto check = [&](auto& self, const Type& cur) -> void {
        const Type& leaf = leaf_type(cur);
        if ((leaf.kind == Kind::Ref || leaf.kind == Kind::RawPtr || leaf.kind == Kind::Slice) && leaf.element) {
            self(self, *leaf.element);
            return;
        }
        if ((leaf.kind == Kind::Cell || leaf.kind == Kind::Channel || leaf.kind == Kind::Phi) && leaf.element) {
            self(self, *leaf.element);
            return;
        }
        auto check_marker = [&](const std::shared_ptr<const CoordinateMarker>& marker_opt) {
            if (!marker_opt) return;
            const CoordinateMarker& marker = *marker_opt;
            if (marker.local)
                fail(at, "E_MODULE_PRIVATE",
                     "exported type alias `" + alias_name + "` cannot refer to local coordinate marker `" +
                         marker.name + "`");
            const auto it = analysis_.structures.find(scoped_name(marker.file, marker.name));
            if (it != analysis_.structures.end() && it->second.decl && !it->second.decl->exported) {
                fail(at, "E_MODULE_PRIVATE",
                     "exported type alias `" + alias_name + "` cannot refer to private type `" +
                         it->second.decl->name + "` of the same module; declare it `export`");
            }
        };
        if (leaf.kind == Kind::Point || leaf.kind == Kind::Affine) check_marker(leaf.frame.marker);
        if (leaf.kind == Kind::Affine) check_marker(leaf.target.marker);
        if (is_checked_result(leaf)) {
            if (leaf.structure && !seen.insert(leaf.structure).second) return;
            self(self, result_success_type(*leaf.structure));
            self(self, result_error_type(*leaf.structure));
            return;
        }
        if (is_option(leaf)) {
            if (leaf.structure && !seen.insert(leaf.structure).second) return;
            self(self, option_payload(*leaf.structure));
            return;
        }
        const auto* structure = (leaf.kind == Kind::Struct || leaf.kind == Kind::RangeValue) ? leaf.structure : nullptr;
        if (!structure) return;
        if (!seen.insert(structure).second) return;
        if (structure->is_tuple()) {
            for (const Type& field : structure->fields) self(self, field);
            return;
        }
        if (const Type* vec_elem = structure->vector_element()) {
            self(self, *vec_elem);
            return;
        }
        if (structure->is_arc() || structure->is_box()) {
            if (!structure->fields.empty()) self(self, structure->fields.front());
            return;
        }
        if (structure->is_sync()) {
            if (const Type* sp = structure->sync_payload()) self(self, *sp);
            return;
        }
        if (structure == checked_error_type().structure ||
            structure == parse_error_type().structure ||
            structure == lock_error_type().structure) {
            return;
        }
        if (structure->type_argument) {
            for (const auto& arg : structure->all_type_arguments()) self(self, arg);
        }
        if (!structure->decl || structure->decl->exported) return;
        const std::string category = structure->decl->range_type ? "type" : structure->decl->variants ? "enum" : "struct";
        fail(at, "E_MODULE_PRIVATE",
             "exported type alias `" + alias_name + "` cannot refer to private " + category + " `" +
                 structure->decl->name + "` of the same module; declare it `export " + category + " " +
                 structure->decl->name + "`");
    };
    check(check, type);
}

void Checker::check_effects(const Effects* loaded_effects) {
    if (restricted_calls_.empty() && supervised_children_.empty()) return;
    const bool reuse = loaded_effects && !uses_frozen_defaults_ && !has_cell_specializations_;
    const auto checked = reuse ? Effects{} : module_effects(loaded_effects);
    const auto& effects = reuse ? *loaded_effects : checked;
    // 문서에서 생략한 본문은 서명으로 호출을 검사할 수 있지만, 순수하다는 근거는 없다.
    // 호출 그래프로 미확인 효과를 전파해 술어와 CPU 작업에서 간접 호출도 검사한다.
    FunctionSet omitted_bodies;
    if (doc_omissions_) {
        for (const Function& fn : program_.functions)
            if (fn.omitted_body) omitted_bodies.insert(&fn);
        for (const Function* fn : analysis_.local_functions)
            if (fn->omitted_body) omitted_bodies.insert(fn);
    }
    const auto unknown_effects = reaching_callers(callers_, omitted_bodies);
    const auto check_restricted_call = [&](const RestrictedCall& entry) {
        const auto& [pos, callee, context, name] = entry;
        const bool is_phi_clone = std::string_view(context) == "Phi.clone";
        const std::string target = std::string(context) + " calls `" + (name.empty() ? callee->name : name) + "`";
        const std::string who = target + ", which can ";
        if (effects.live_io.contains(callee))
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "perform binary I/O [CL-72]" : "perform binary I/O"));
        if (std::string_view(context) == "REPL call") return;
        if (effects.output.contains(callee)) {
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "write output [CL-72]" : "write output"));
        }
        if (effects.input.contains(callee)) {
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "read input [CL-72]" : "read input"));
        }
        if (effects.cell_writes.contains(callee))
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "modify a Cell [CL-72]" : "modify a Cell"));
        if (effects.tasks.contains(callee)) {
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "run tasks, create channels, access atomics or read the clock [CL-72]"
                                     : "run tasks, create channels, access atomics or read the clock"));
        }
        if (effects.ffi.contains(callee)) {
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "call extern \"C\" FFI [CL-72]" : "call extern \"C\" FFI"));
        }
        if (effects.phi_reveals.contains(callee)) {
            fail(pos, (std::string_view(context) == "Phi.map closure" || is_phi_clone) ? "E_PHI" : "E_TYPE",
                 who + "reveal PHI [CL-72]");
        }
        if ((std::string_view(context) == "Phi.map closure" || is_phi_clone) && effects.assertions.contains(callee)) {
            fail(pos, "E_PHI", who + "invoke `assert` [CL-72]");
        }
        if (effects.debug_hooks.contains(callee)) {
            fail(pos, (std::string_view(context) == "Phi.map closure" || is_phi_clone) ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "invoke dev instrumentation [CL-72]" : "invoke dev instrumentation"));
        }
        if (effects.unsafe_blocks.contains(callee)) {
            fail(pos, (std::string_view(context) == "Phi.map closure" || is_phi_clone) ? "E_PHI" : "E_TYPE",
                 who + (is_phi_clone ? "execute an unsafe block [CL-72]" : "execute an unsafe block"));
        }
        if (unknown_effects.contains(callee))
            fail(pos, is_phi_clone ? "E_PHI" : "E_TYPE",
                 target + ", whose effects cannot be verified because a function body is omitted" +
                     (is_phi_clone ? " [CL-72]" : ""));
    };
    for (const auto& entry : restricted_calls_) {
        if (std::string_view(entry.context) == "Phi.clone") check_restricted_call(entry);
    }
    for (const auto& entry : restricted_calls_) {
        if (std::string_view(entry.context) != "Phi.clone") check_restricted_call(entry);
    }
    for (const auto& [pos, callee, name] : supervised_children_) {
        if (effects.phi_maps.contains(callee)) {
            fail(pos, "E_PHI",
                 "supervised task or failure handler `" + name + "` cannot call `Phi.map` [CL-72]");
        }
    }
}

bool Checker::is_param_borrowed_slice_origin(const Expr& expr, const Scope& scope,
                                             std::string* local_name) const {
    const auto it = analysis_.exprs.find(&expr);
    if (it != analysis_.exprs.end() && it->second.param_borrow) return true;
    const Expr* cur = &expr;
    if (cur->kind == Expr::Kind::Unary && (cur->text == "&" || cur->text == "&mut") && !cur->args.empty()) {
        const Expr& inner = cur->args.front();
        cur = (inner.kind == Expr::Kind::Index && inner.args.size() == 2 &&
               inner.args[1].kind == Expr::Kind::Range)
            ? &inner.args[0] : &inner;
    }
    const Expr& root = place_root(*cur);
    if (root.kind == Expr::Kind::Name) {
        if (const auto* b = scope.find(root.text); b && b->param_borrow) return true;
        if (local_name && local_name->empty()) *local_name = root.text;
    }
    return false;
}

void Checker::check_slice_return_origin(const Expr& expr, const Scope& scope) const {
    std::string local_name;
    if (!is_param_borrowed_slice_origin(expr, scope, &local_name)) {
        fail(expr.pos, "E_BORROW",
             "cannot return a slice borrowing local variable `" +
                 (local_name.empty() ? std::string("value") : local_name) + "`");
    }
}

void Checker::check_return(Position pos, const std::vector<Expr>& values, const Scope& scope) {
    const Function& fn = *current_function_;
    const Signature& sig = analysis_.signatures.at(&fn);
    if (fn.parameter_default) fail(pos, "E_TYPE", "return cannot leave a parameter default expression");
    if (in_cell_) fail(pos, "E_TYPE", "return requires a function");
    if (in_closure_ && !fn.owned_future_body && !fn.annotated_move_closure) fail(pos, "E_TYPE", fn.local
        ? "use a tail expression to return a closure result"
        : "use a tail expression to return a move closure result");
    if (in_contract_ && !in_phi_map_) fail(pos, "E_TYPE", "a contract predicate cannot return from its enclosing function");
    if (scope_depth_ > 0) {
        fail(pos, "E_TYPE",
             "`return` inside a `task::scope` or `task::timeout_at` body is not supported; "
             "let the body finish and return after the awaited scope");
    }
    if (values.empty()) {
        if (fn.owned_future_body && sig.result.kind == Kind::Never) {
            analysis_.signatures.at(&fn).result = void_type();
        } else if (sig.result.kind != Kind::Void) {
            fail(pos, "E_TYPE", "bare `return;` in `" + fn.name + "`, which must return " +
                 type_text(sig.result) + "; return a value of that type");
        }
    } else if (fn.owned_future_body) {
        check_future_return(values.front(), scope, false);
    } else {
        const Expr& expr = values.front();
        Type returned;
        if (sig.result.kind == Kind::Slice) {
            returned = check_expected(expr, scope, sig.result);
            if (returned.kind != Kind::Never) check_slice_return_origin(expr, scope);
        } else if (sig.result.is_borrowed_value() &&
                   (is_mut_borrow(expr) || cell_address(expr) || expr.kind == Expr::Kind::Name)) {
            returned = sig.result.is_exclusive_borrow() ? check_exclusive_structure_argument(expr, scope)
                                                        : check_shared_structure_argument(expr, scope);
            const Expr& place = (is_mut_borrow(expr) || cell_address(expr)) ? expr.args.front() : expr;
            const Expr& root = place_root(place);
            const auto* b = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
            if (!b || !b->param_borrow) {
                fail(expr.pos, "E_BORROW",
                     "cannot return a reference to local variable `" +
                         (root.kind == Expr::Kind::Name ? root.text : std::string("value")) + "`");
            }
        } else {
            returned = check_expected(expr, scope, sig.result);
        }
        require_function_result(fn, sig, returned, expr.pos);
    }
}

void Checker::check_binding_use(const Statement& st, const Scope& scope) {
    const auto use = binding_uses_.find(&st);
    if (use == binding_uses_.end() || use->second != BindingUse::Unread) return;
    const bool patterned = st.kind == Statement::Kind::LetElse;
    const auto& name = patterned ? st.patterns.front().path : st.name;
    const auto pos = patterned ? st.patterns.front().pos : st.name_pos;
    const bool result = is_checked_result(scope.locals.at(name));
    const Diagnostic diagnostic{pos, "E_TYPE",
        std::string(result ? "unused Result" : "unused owned future") + " bound to `" + name +
        (result ? "`; handle it" : "`; await it") + " or bind it with `let _ =`", true};
    if (prefix_diagnostics_.size() >= local_body_recovery_limit_) throw diagnostic;
    prefix_diagnostics_.push_back(diagnostic);
    sort_body_diagnostics_ = true;
    use->second = BindingUse::Reported;
}

Type Checker::binding_type(const Statement& st, const Scope& scope) {
    const Expr& value = st.values.front();
    const std::string label = std::string(st.is_mutable ? "var " : "let ") + (st.name.empty() ? "pattern" : st.name);
    if (st.annotation.name.empty()) {
        const bool discard_call = explicit_discard(st) &&
                                  (value.kind == Expr::Kind::Call || value.kind == Expr::Kind::Method);
        const Expr* previous = std::exchange(discarded_call_, discard_call ? &value : nullptr);
        Type type;
        try { type = check_expr(value, scope); }
        catch (...) { discarded_call_ = previous; throw; }
        discarded_call_ = previous;
        if (type.kind == Kind::Void && !analysis_.exprs.at(&value).discarded_async_call)
            fail(value.pos, "E_TYPE", "`" + label + "` cannot bind a void value; the expression produces no result");
        return resolve_type_vars(type);
    }
    Type bound = resolve_type(st.annotation);
    if (bound.kind == Kind::Void)
        fail(st.annotation.pos, "E_TYPE", "`" + label + "` cannot be annotated as void; use a value type");
    const Type actual = check_expected(value, scope, bound);
    require_assignable(bound, actual, value.pos, label);
    const Type resolved = resolve_type_vars(actual);
    return resolve_type_vars(bound.kind == Kind::Array || bound.is_text() || st.is_mutable
        ? join_types(bound, resolved) : bound);
}

void Checker::borrow_vector_element(Type& type, const FieldName& binding, std::size_t level) {
    const Kind leaf = leaf_type(type).kind;
    if (leaf == Kind::Channel || leaf == Kind::Atomic)
        fail(binding.pos, "E_BORROW", "a shared Vec element cannot expose a mutable shared handle");
    if (type.owned_text) {
        type = string_view_type();
        type.text_loans.push_back({TextLoan::Origin::Local, level, binding.pos, binding.name});
    } else if (is_owned(type)) {
        type = with_borrow(std::move(type), Mutability::Shared);
    }
}

Type Checker::check_cell_reference(const Expr& e, const Scope& scope) {
    if (in_cell_) fail(e.pos, "E_TYPE", "shared Cell references are not supported at the prompt");
    if (cell_alias(e, scope)) return check_name(e, scope);
    if (!cell_address(e)) fail(e.pos, "E_TYPE", "expected &owner or the name of a shared Cell reference");
    const Expr& owner = e.args.front();
    if (owner.kind == Expr::Kind::Name) capture_contextual_none(owner, scope);
    const auto* binding = owner.kind == Expr::Kind::Name ? scope.find(owner.text) : nullptr;
    if (!binding || (binding->kind != Kind::Cell && !binding->captured_cell))
        fail(owner.pos, "E_TYPE", "a shared Cell reference needs a named Cell<i32> owner");
    check_name(owner, scope);
    return record(e, cell_ref_type(cell_element(*binding)));
}

Type Checker::check_reborrow_chain(const Expr& borrow_expr, const Expr& deref_operand, const Scope& scope, bool is_mut) {
    std::vector<const Expr*> stars;
    const Expr* base = &deref_operand;
    while (base->kind == Expr::Kind::Unary && compact(base->text) == "*") {
        stars.push_back(base);
        base = &base->args.front();
    }
    std::reverse(stars.begin(), stars.end());
    Type cur = base->kind == Expr::Kind::Name && shared_structure_place(*base, scope)
        ? check_name(*base, scope, true)
        : check_expr(*base, scope);
    if (cur.kind == Kind::Never) {
        for (const Expr* star : stars) record(*star, cur);
        return record(borrow_expr, cur);
    }
    const Expr& root = place_root(*base);
    const auto* ib = place_binding(*base, scope);
    bool saw_shared_ref = false;
    const bool base_box_immutable = !cur.is_ref() && is_box(cur) &&
                                    (!ib || !(ib->is_mutable || ib->is_exclusive_borrow()));
    for (const Expr* star : stars) {
        if (cur.is_ref() && cur.is_borrowed_value()) {
            if (!cur.is_exclusive_borrow()) saw_shared_ref = true;
            cur = strip_borrow(cur);
        } else if (!cur.is_ref() && is_box(cur)) {
            cur = box_payload(cur);
        } else {
            fail(star->pos, "E_TYPE",
                 "cannot reborrow non-reference type `" + display_type(cur) + "`");
        }
        record(*star, cur);
    }
    if (is_mut && saw_shared_ref) {
        fail(borrow_expr.pos, "E_BORROW", "cannot mutably borrow through a shared `&` reference");
    }
    if (is_mut && base_box_immutable) {
        fail(borrow_expr.pos, "E_BORROW", "cannot mutably borrow through an immutable `Box`");
    }
    if (is_mut && in_contract_ && root.kind == Expr::Kind::Name) {
        if (const auto* rb = scope.find(root.text); rb && predicate_outer_->find(root.text) == rb) {
            fail(borrow_expr.pos, "E_TYPE",
                 "a contract or assert predicate cannot mutably borrow an enclosing binding");
        }
    }
    if (is_mut && cur.kind == Kind::Secret) {
        fail(borrow_expr.pos, "E_PHI",
             "cannot form a mutable `&mut " + type_text(cur) + "` reference [CL-43]");
    }
    if (cur.kind == Kind::Void || cur.kind == Kind::Never || cur.kind == Kind::TaskScope ||
        cur.kind == Kind::Closure || is_sync_guard(cur) || (is_mut && cur.kind == Kind::PatientId)) {
        fail(borrow_expr.pos, "E_TYPE",
             "cannot form a " + std::string(is_mut ? "mutable" : "shared") +
                 " reference to `" + type_text(cur) + "`");
    }
    ExprInfo info;
    info.type = ref_type(std::move(cur), is_mut ? Mutability::Mutable : Mutability::Shared);
    info.is_reborrow = true;
    info.param_borrow = ib && ib->param_borrow;
    return record(borrow_expr, std::move(info));
}

Type Checker::check_shared_structure_argument(const Expr& e, const Scope& scope) {
    if (e.kind == Expr::Kind::Name) {
        Type type = check_name(e, scope, true);
        if (type.is_ref() || type.is_slice()) type = with_borrow(std::move(type), Mutability::Shared);
        return type;
    }
    if (!cell_address(e))
        fail(e.pos, "E_BORROW", "a shared structure argument needs &owner or a shared parameter name");
    const auto& owner = e.args.front();
    if (owner.kind == Expr::Kind::Unary && compact(owner.text) == "*") {
        return check_reborrow_chain(e, owner, scope, false);
    }
    const Expr& root = place_root(owner);
    if (root.kind != Expr::Kind::Name)
        fail(e.pos, "E_BORROW", "a shared structure argument needs &owner, a field of &owner or a shared parameter name");
    Type type = owner.kind == Expr::Kind::Name ? check_name(owner, scope, true) : check_expr(owner, scope);
    if (owner.kind == Expr::Kind::Name && type.is_borrowed_value() && !type.is_exclusive_borrow())
        fail(e.pos, "E_BORROW", "pass an already shared structure parameter by name");
    const Type& val = type.referent();
    if (val.is_borrowed() || val.kind == Kind::Void || val.kind == Kind::Never ||
        val.kind == Kind::TaskScope || val.kind == Kind::Closure || is_sync_guard(val))
        fail(owner.pos, "E_TYPE", "cannot form a shared reference to `" + type_text(val) + "`");
    return record(e, with_borrow(std::move(type), Mutability::Shared));
}

Type Checker::check_exclusive_structure_argument(const Expr& e, const Scope& scope) {
    if (e.kind == Expr::Kind::Name) {
        Type type = check_name(e, scope, true);
        if (!type.is_exclusive_borrow())
            fail(e.pos, "E_BORROW", "a mutable &mut argument needs `&mut owner` or an `&mut` parameter");
        analysis_.exprs.at(&e).forwards_mutable_borrow = true;
        return type;
    }
    if (!is_mut_borrow(e))
        fail(e.pos, "E_BORROW", "a mutable &mut argument needs `&mut owner` or an `&mut` parameter");
    const auto& owner = e.args.front();
    if (owner.kind == Expr::Kind::Unary && compact(owner.text) == "*") {
        return check_reborrow_chain(e, owner, scope, true);
    }
    const Expr& root = place_root(owner);
    if (root.kind != Expr::Kind::Name)
        fail(e.pos, "E_BORROW", "a mutable &mut argument needs `&mut owner`, a field of `&mut owner`, or an `&mut` parameter");
    const auto* binding = scope.find(root.text);
    if (!binding || (!binding->is_mutable && !binding->is_exclusive_borrow()))
        fail(owner.pos, "E_BORROW", "cannot mutably borrow immutable binding `" + root.text + "`; declare it with `var`");
    if (in_contract_ && predicate_outer_->find(root.text) == binding)
        fail(e.pos, "E_TYPE", "a contract or assert predicate cannot mutably borrow an enclosing binding");
    Type type = owner.kind == Expr::Kind::Name ? check_name(owner, scope, true) : check_expr(owner, scope);
    if (type.is_borrowed_value() && !type.is_exclusive_borrow())
        fail(e.pos, "E_BORROW", "cannot mutably borrow through a shared `&` reference");
    const Type& val = type.referent();
    if (val.kind == Kind::Secret)
        fail(owner.pos, "E_PHI", "cannot form a mutable `&mut " + type_text(val) + "` reference [CL-43]");
    if (val.is_borrowed() || val.kind == Kind::Void || val.kind == Kind::Never ||
        val.kind == Kind::TaskScope || val.kind == Kind::Closure || is_sync_guard(val) ||
        val.kind == Kind::PatientId)
        fail(owner.pos, "E_TYPE", "cannot form a mutable reference to `" + type_text(val) + "`");
    return record(e, with_borrow(std::move(type), Mutability::Mutable));
}

Type Checker::check_let(const Statement& st, Scope& scope) {
    require_new_binding(st.name, scope, st.pos);
    const Expr& value = st.values.front();
    Type bound;
    ExprInfo constant;
    if (st.is_const) {
        bound = resolve_type(st.annotation);
        if (bound.kind == Kind::Int8 || bound.kind == Kind::Int16 || bound.kind == Kind::Char ||
            is_i32_quantity(bound) || bound.kind == Kind::RangeValue) {
            require_constant_expression(value, &scope);
            require_signature_type(bound, check_constant_value(value, scope, bound), value.pos, "const initializer");
            auto folded = fold_constant(value);
            constant = folded;
            analysis_.exprs.at(&value) = std::move(folded);
        } else if (!is_unsigned_integer(bound.kind)) {
            fail(st.annotation.pos, "E_TYPE",
                 "a block const requires i8, i16, u8, u16, u32, u64, usize, char, i32[unit] or a range type");
        } else constant.unsigned_literal = check_const_unsigned(value, bound, &scope);
    } else if ((value.kind == Expr::Kind::MoveClosure || value.kind == Expr::Kind::Closure) &&
               !(value.kind == Expr::Kind::Closure && st.annotation.kind == TypeExpr::Kind::FnPtr)) {
        if ((st.is_mutable && value.kind != Expr::Kind::MoveClosure) || in_cell_ || !st.annotation.empty())
            fail(st.pos, "E_TYPE", value.kind == Expr::Kind::MoveClosure
                 ? "a move closure requires an unannotated local let or var binding in a function"
                 : "a closure requires an unannotated local let binding in a function");
        const auto& closure = check_closure(value, scope);
        if (closure.access == CaptureAccess::Mutate && !st.is_mutable)
            fail(st.pos, "E_TYPE", "a FnMut closure must be bound with var");
        for (const auto& capture : closure.captures)
            if (capture.owned) note_drops(*scope.find(capture.name), value.pos);
        bound = record_closure(value, closure);
    } else if (cell_address(value, scope) || cell_alias(value, scope) || st.annotation.is_shared_cell_ref()) {
        if (st.is_mutable || (!st.annotation.empty() && !st.annotation.is_shared_cell_ref()))
            fail(st.pos, "E_TYPE", "a shared Cell reference requires an immutable let binding");
        bound = check_cell_reference(value, scope);
        if (!st.annotation.empty()) {
            require_signature_type(cell_reference_type(st.annotation), bound, st.pos, "Cell reference");
        }
    } else if (st.annotation.is_slice()) {
        require_reference_let(st);
        bound = binding_type(st, scope);
        require_signature_type(resolve_type(st.annotation), bound, value.pos, "let " + st.name);
    } else if (st.annotation.kind == TypeExpr::Kind::Ref && !st.annotation.is_str_ref()) {
        require_reference_let(st);
        const Type expected_ref = resolve_ref_target_type(st.annotation, st.annotation.pos, st.annotation.is_mut);
        if (value.kind == Expr::Kind::Name ||
            (expected_ref.is_exclusive_borrow() && is_mut_borrow(value)) ||
            (!expected_ref.is_exclusive_borrow() && cell_address(value))) {
            if (expected_ref.referent().kind == Kind::Array) {
                bound = check_expected(value, scope, expected_ref);
            } else {
                bound = expected_ref.is_exclusive_borrow()
                    ? check_exclusive_structure_argument(value, scope)
                    : check_shared_structure_argument(value, scope);
            }
        } else {
            bound = check_expected(value, scope, expected_ref);
        }
        require_signature_type(expected_ref, bound, value.pos, "local reference binding");
    } else {
        bound = binding_type(st, scope);
        // 호출이나 분기에서 추론된 &T도 명시한 참조와 같은 규칙을 따른다.
        if (bound.is_borrowed_value()) require_reference_let(st);
    }
    if (!bound.text_loans.empty() && (st.is_mutable || in_cell_))
        fail(value.pos, "E_BORROW", "a borrowed string requires an immutable local binding in a function");
    if (!bound.text_loans.empty() && bound.is_owned_text()) bound.owned_text = false;
    if (const auto vit = analysis_.exprs.find(&value);
        vit != analysis_.exprs.end() && vit->second.temp_array_slice) {
        fail(value.pos, "E_BORROW",
             "cannot bind a slice of a temporary array literal to a local variable; bind the array to a local variable first");
    }
    const bool derived_param_borrow = [&]() -> bool {
        if (!bound.is_borrowed_value()) return false;
        if (bound.kind == Kind::Slice) return is_param_borrowed_slice_origin(value, scope);
        if (value.kind == Expr::Kind::Unary && (value.text == "&" || value.text == "&mut")) {
            const Expr& root = place_root(value.args.front());
            const auto* b = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
            return b && b->param_borrow;
        }
        if (value.kind == Expr::Kind::Name) {
            const auto* b = scope.find(value.text);
            return b && b->param_borrow;
        }
        return false;
    }();
    mark_bound_to_local(bound);
    bound.type_id = analysis_.types.intern_type(bound);
    analysis_.locals.insert_or_assign(&st, bound);
    if (infer_ctx_) infer_ctx_->recorded_locals.push_back(&st);
    auto& binding = scope.locals.emplace(st.name, BindingType(std::move(bound), st.is_mutable, st.pos)).first->second;
    binding.param_borrow = derived_param_borrow;
    binding.constant_i8 = constant.i8_literal;
    binding.constant_i16 = constant.i16_literal;
    binding.constant_i32 = constant.i32_literal;
    binding.constant_unsigned = constant.unsigned_literal;
    binding.constant_i64 = constant.i64_literal;
    binding.constant_char = constant.char_literal;
    binding.constant_f32 = constant.f32_literal;
    return resolve_type_vars(analysis_.exprs.at(&st.values.front()).type);
}

void Checker::require_function_result(const Function& fn, const Signature& sig, const Type& actual_raw,
                                 Position pos) {
    const Type actual = resolve_type_vars(actual_raw);
    if (actual.kind == Kind::Never) return;
    reject_local_text_escape(actual, 0, pos);
    merge_text_loans(analysis_.signatures.at(&fn).returned_text, actual.text_loans);
    infer_result_from(sig.result, actual, pos);
    if (sig.result.kind == Kind::Void) {
        if (actual.kind != Kind::Void) {
            fail(pos, "E_TYPE",
                 "`" + fn.name + "` returns void but this produces " + display_type(actual) +
                     "; remove the value or declare `-> " + display_type(actual) + "`");
        }
        return;
    }
    require_signature_type(sig.result, actual, pos, "return value of `" + fn.name + "`");
}

std::string Checker::unit_advice(const Type& want, const Type& have, Position pos) {
    if (!have.quantity) {
        return "a bare f64 carries no unit; write the literal with a unit (e.g. 1.0[" +
               unit_text(want.unit) + "]) or attach one explicitly with `as " +
               type_text(want) + "`";
    }
    try {
        static_cast<void>(unit_conversion(have.unit, want.unit, pos));
    } catch (const Diagnostic& d) {
        return d.message;
    }
    return "both measure the same dimension at a different scale and Salus never converts "
           "implicitly; convert explicitly with `as " +
           type_text(want) + "`";
}

void Checker::require_assignable(const Type& raw_expected, const Type& raw_actual, Position pos,
                            const std::string& what) const {
    Type expected = resolve_type_vars(raw_expected);
    Type actual = resolve_type_vars(raw_actual);
    if (actual.kind == Kind::Never || same_type(expected, actual)) {
        require_text_representation(expected, actual, pos);
        return;
    }
    if (contains_infer_var(expected) || contains_infer_var(actual)) {
        bool unit_mismatch = false;
        if (try_unify(expected, actual, pos, &unit_mismatch)) {
            const Type unified_exp = resolve_type_vars(expected);
            const Type unified_act = resolve_type_vars(actual);
            require_text_representation(unified_exp, unified_act, pos);
            return;
        }
        if (unit_mismatch && actual.is_numeric_var() && !expected.is_numeric_var() &&
            (expected.kind == Kind::Float32 || expected.kind == Kind::Number ||
             expected.kind == Kind::Int32 || expected.kind == Kind::Int64)) {
            actual.kind = expected.kind;
            actual.infer_var = 0;
        } else {
            if (contains_infer_var(expected)) expected = materialize_default(expected, pos);
            if (contains_infer_var(actual)) actual = materialize_default(actual, pos);
            if (same_type(expected, actual)) {
                require_text_representation(expected, actual, pos);
                return;
            }
        }
    }
    if (actual.kind == Kind::Void) {
        fail(pos, "E_TYPE",
             what + " expects " + type_text(expected) +
                 ", but the expression produces no value (void)");
    }
    if (is_protected(actual) && !is_protected(expected) && expected.kind != Kind::Void) {
        fail(pos, "E_PHI",
             what + " expects unprotected " + type_text(expected) + " but receives protected " +
                 type_text(actual) +
                 "; this would leak patient data, so keep the value protected");
    }
    if (expected.kind == actual.kind) {
        switch (expected.kind) {
        case Kind::Int32: case Kind::Int64: {
            const char* advice = !expected.quantity ? "; integer quantities cannot implicitly lose their units" :
                !actual.quantity ? "; use a unit literal or attach the unit with `as`" :
                "; conversion between integer units must be explicit";
            fail(pos, "E_UNIT", what + " expects " + type_text(expected) + " but receives " + type_text(actual) + advice);
        }
        case Kind::Float32:
            fail(pos, "E_UNIT", what + " expects " + type_text(expected) + " but receives " + type_text(actual));
        case Kind::Number:
            fail(pos, "E_UNIT",
                 what + " expects " + type_text(expected) + " but receives " +
                     type_text(actual) + "; " + unit_advice(expected, actual, pos));
        case Kind::Point:
            fail(pos, "E_SPACE",
                 what + " expects " + type_text(expected) + " but receives " +
                     type_text(actual) + frame_change(actual.frame, expected.frame,
                         "; transform it explicitly", ", e.g. "));
        case Kind::Affine:
            fail(pos, "E_SPACE",
                 what + " expects " + type_text(expected) + " but receives " +
                     type_text(actual) + "; use a transform between the intended frames");
        case Kind::Array:
            // 길이가 같으면 원소 불일치로 진단을 결정한다.
            if (expected.length == actual.length) {
                require_assignable(*expected.element, *actual.element, pos, what + " element");
            }
            break;
        case Kind::Slice:
            if (expected.element && actual.element) {
                const Type& ew = leaf_type(*expected.element);
                const Type& aw = leaf_type(*actual.element);
                const bool exact_elem = same_type(*expected.element, *actual.element) &&
                                        ew.quantity == aw.quantity &&
                                        ew.owned_text == aw.owned_text &&
                                        ew.is_str_ref() == aw.is_str_ref();
                if (expected.is_mutable_slice() && !actual.is_mutable_slice()) {
                    if (exact_elem) {
                        fail(pos, "E_BORROW",
                             what + " expects `" + type_text(expected) + "` but receives `" + type_text(actual) +
                                 "`; cannot coerce shared slice to mutable slice");
                    }
                } else if (exact_elem) {
                    return;
                } else if (same_type(*expected.element, *actual.element)) {
                    if (ew.quantity != aw.quantity) {
                        fail(pos, "E_UNIT",
                             what + " expects `" + type_text(expected) + "` but receives `" + type_text(actual) +
                                 "`; slice element dimensionless units must match exactly");
                    }
                    if (ew.owned_text != aw.owned_text || ew.is_str_ref() != aw.is_str_ref()) {
                        fail(pos, "E_TYPE",
                             what + " expects `" + type_text(expected) + "` but receives `" + type_text(actual) +
                                 "`; slice element text types must match exactly (String vs str)");
                    }
                } else {
                    require_assignable(*expected.element, *actual.element, pos, what + " element");
                }
            }
            break;
        case Kind::Ref:
            if (expected.element && actual.element) {
                if (expected.mutability == Mutability::Shared && actual.mutability == Mutability::Mutable &&
                    same_type(*expected.element, *actual.element)) {
                    require_text_representation(expected, actual, pos);
                    return;
                }
                if (expected.mutability == Mutability::Mutable && actual.mutability == Mutability::Shared &&
                    same_type(*expected.element, *actual.element)) {
                    fail(pos, "E_BORROW",
                         what + " expects `&mut " + type_text(*expected.element) + "` but receives `&" +
                             type_text(*actual.element) + "`; cannot coerce shared reference to mutable reference");
                }
            }
            break;
        default:
            break;
        }
    }
    const std::string want = type_text(expected);
    const std::string have = type_text(actual);
    const Type& exp_val = expected.referent();
    const Type& act_val = actual.referent();
    std::string note = ((exp_val.kind == Kind::Struct && act_val.kind == Kind::Struct) ||
                        (exp_val.kind == Kind::RangeValue && act_val.kind == Kind::RangeValue))
        ? distinct_note(*exp_val.structure, *act_val.structure) : std::string();
    if (note.empty() && want == have)
        note = "; these are distinct types with the same spelling";
    fail(pos, "E_TYPE", what + " expects " + want + " but receives " + have + note);
}

std::string Checker::distinct_note(const StructInfo& expected, const StructInfo& actual) const {
    if (&expected == &actual || expected.decl->name != actual.decl->name) return {};
    if (expected.decl == actual.decl && expected.type_argument && actual.type_argument)
        return "; the struct type arguments must match";
    if (const Type* want = expected.vector_element()) {
        if (const Type* have = actual.vector_element()) {
            return want->kind == Kind::Struct && have->kind == Kind::Struct
                ? distinct_note(*want->structure, *have->structure) : std::string();
        }
    }
    return "; these are distinct types declared in " + module_of(expected) + " (line " +
           std::to_string(expected.decl->pos.line) + ") and " + module_of(actual) + " (line " +
           std::to_string(actual.decl->pos.line) + ")";
}

void Checker::require_signature_type(const Type& expected, const Type& actual, Position pos,
                                const std::string& what) const {
    require_assignable(expected, actual, pos, what);
    const Type& want_text = leaf_type(expected);
    if (want_text.is_text() && !want_text.owned_text && leaf_type(actual).is_owned_text())
        fail(pos, "E_TYPE", what + " would erase String ownership. Use the String type at this boundary");
    if ((expected.kind != Kind::Array || actual.kind != Kind::Array) &&
        (expected.kind != Kind::Slice || actual.kind != Kind::Slice)) return;
    // 별도로 검사되는 함수는 선언된 원소 타입만 본다.
    // f64[1]과 태그 없는 f64의 구분을 유지해야 한다.
    const Type* want = &expected;
    const Type* have = &actual;
    while (want->kind == Kind::Array || want->kind == Kind::Slice) {
        want = want->element.get();
        have = have->element.get();
    }
    if (have->quantity && !want->quantity) {
        fail(pos, "E_UNIT", what + " would erase the array element's dimensionless unit; "
             "declare the element type as f64[1]");
    }
}

void Checker::require_displayable(const Type& t, Position pos, const std::string& what) const {
    const Type& tv = t.referent();
    if (tv.kind == Kind::Struct) fail(pos, "E_TYPE", what + " needs a displayable field of " + display_type(t));
    if (tv.kind == Kind::Cell)
        fail(pos, "E_TYPE", what + " cannot display opaque Cell<i32>; display its value with `.get()`");
    if (tv.kind == Kind::Atomic) {
        fail(pos, "E_TYPE",
             what + " cannot display opaque " + display_type(t) + "; display its value with `.load()`");
    }
    if (tv.kind == Kind::Channel || tv.kind == Kind::TaskScope || tv.kind == Kind::JobPriority ||
        tv.kind == Kind::RoundingMode) {
        fail(pos, "E_TYPE", what + " cannot display opaque " + display_type(t));
    }
    if (tv.kind == Kind::Array) {
        fail(pos, "E_TYPE",
             what + " cannot display " + display_type(t) +
                 " directly; display an element such as `values[0]` or the length `values.len()`");
    }
    if (tv.kind == Kind::Slice) {
        fail(pos, "E_TYPE",
             what + " cannot display " + display_type(t) +
                 " directly; display an element such as `values[0]` or the length `values.len()`");
    }
}

Type Checker::record(const Expr& e, ExprInfo info) {
    info.parameter_default = current_function_ && current_function_->parameter_default;
    uses_owned_ = uses_owned_ || is_owned(info.type) || info.type.is_borrowed_value();
    // 이 구문들은 값을 만들기 전에 모든 인자의 평가를 끝내야 한다.
    if (e.kind == Expr::Kind::Call || e.kind == Expr::Kind::Method ||
        e.kind == Expr::Kind::Format || e.kind == Expr::Kind::Construct) {
        for (const Expr& arg : e.args) {
            if (analysis_.exprs.at(&arg).type.kind == Kind::Never) {
                info.type = simple_type(Kind::Never);
                break;
            }
        }
    }
    for (const auto& argument : info.default_arguments) {
        const auto checked = analysis_.exprs.find(&argument.second->default_expression());
        if (checked != analysis_.exprs.end() && checked->second.type.kind == Kind::Never) {
            info.type = simple_type(Kind::Never);
            break;
        }
    }
    info.type.type_id = analysis_.types.intern_type(info.type);
    Type t = info.type;
    analysis_.exprs[&e] = std::move(info);
    if (infer_ctx_ && !infer_ctx_->finalizing) infer_ctx_->recorded_exprs.push_back(&e);
    return t;
}

} // namespace salus::engine_detail
