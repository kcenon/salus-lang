#include "engine_checker.hpp"
#include <algorithm>
#include <unordered_map>

namespace salus::engine_detail {

Type Checker::check_method(const Expr& e, const Scope& scope, const Type* expect) {
    if (e.args.empty()) {
        fail(e.pos, "E_TYPE", "malformed method call without a receiver");
    }
    // 스코프 메서드는 자신의 어휘적 바인더를 직접 빌린다.
    const Expr& target = e.args[0];
    if (target.kind == Expr::Kind::Name) capture_contextual_none(target, scope);
    const auto* bound = target.kind == Expr::Kind::Name ? scope.find(target.text) : nullptr;
    if (bound && bound->kind == Kind::TaskScope) {
        if (e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "a task scope method does not take a type argument");
        return check_scope_method(e, scope, *bound);
    }
    Type receiver;
    if (target.kind == Expr::Kind::Unary && compact(target.text) == "*") {
        const Expr& inner = target.args.front();
        const Type ref_t = inner.kind == Expr::Kind::Name && shared_structure_place(inner, scope)
            ? check_name(inner, scope, true)
            : check_expr(inner, scope);
        if (ref_t.kind == Kind::Never) return record(e, ref_t);
        if ((!ref_t.is_ref() || !ref_t.is_borrowed_value()) && !is_box(ref_t)) {
            fail(target.pos, "E_TYPE",
                 "cannot dereference a value of type " + display_type(ref_t) + " that is not a reference");
        }
        Type inner_t = ref_t.is_ref() ? strip_borrow(ref_t) : box_payload(ref_t);
        record(target, inner_t);
        receiver = ref_t.is_ref() ? ref_t : std::move(inner_t);
    } else {
        receiver = bound && (bound->is_cell_ref() || bound->is_borrowed_value())
            ? check_name(target, scope, true)
            : check_expr(target, scope);
    }
    require_value(receiver, e.args[0].pos, "method `." + e.text + "()`");
    const std::string& name = e.text;
    if (is_box(receiver.referent()) && name == "clone" && !e.method_type_argument) {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        check_cloneable_type(box_payload(receiver.referent()), e.pos);
        ExprInfo info;
        info.method = Method::BoxClone;
        info.type = struct_type(*receiver.referent().structure);
        return record(e, std::move(info));
    }
    if (const bool arc_init = is_arc(receiver); arc_init && name == "clone" && !e.method_type_argument) {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        ExprInfo info;
        info.method = Method::ArcClone;
        info.type = struct_type(*receiver.struct_info());
        return record(e, std::move(info));
    }
    std::size_t box_deref_depth = 0;
    if (!is_arc(receiver)) {
        while (is_box(receiver.referent())) {
            const Type inner = box_payload(receiver.referent());
            receiver = receiver.is_ref() && receiver.is_borrowed_value()
                ? ref_type(inner, receiver.is_exclusive_borrow() ? Mutability::Mutable : Mutability::Shared)
                : inner;
            ++box_deref_depth;
        }
    }
    const bool shared_owner = is_arc(receiver);
    const Type result = [&]() -> Type {
    const Type& target_type = arc_receiver_type(receiver);
    Type recv_val = resolve_type_vars(receiver.referent());
    if (recv_val.kind == Kind::RawPtr) {
        if (name == "is_null") {
            if (e.method_type_argument)
                fail(e.method_type_argument->pos, "E_TYPE", "method `.is_null()` does not take a type argument");
            require_arity(e, ".is_null", 0, e.args.size() - 1);
            ExprInfo info;
            info.method = Method::PtrIsNull;
            info.type = simple_type(Kind::Bool);
            return record(e, std::move(info));
        }
        if (name == "cast") {
            require_arity(e, ".cast", 0, e.args.size() - 1);
            if (!e.method_type_argument || !e.extra_method_type_arguments.empty()) {
                fail(e.pos, "E_TYPE", "`.cast` requires one target type argument, e.g. `p.cast::<i32>()`");
            }
            Type target_elem = resolve_type(*e.method_type_argument, e.method_type_argument->pos);
            if (leaf_type(target_elem).kind == Kind::Slice) {
                fail(e.method_type_argument->pos, "E_TYPE",
                     "a raw pointer cannot point to a slice type `" + type_text(target_elem) + "`");
            }
            if (is_protected(target_elem)) {
                fail(e.method_type_argument->pos, "E_PHI",
                     "protected type `" + type_text(target_elem) + "` cannot be used behind a raw pointer");
            }
            ExprInfo info;
            info.method = Method::PtrCast;
            info.type = raw_ptr_type(std::move(target_elem), recv_val.is_mutable_ptr());
            return record(e, std::move(info));
        }
        if (name == "add" || name == "sub" || name == "offset" || name == "wrapping_add" ||
            name == "wrapping_sub" || name == "wrapping_offset" || name == "byte_add" ||
            name == "byte_sub" || name == "byte_offset") {
            fail(e.pos, "E_TYPE",
                 "pointer arithmetic method `." + name + "()` on `" + display_type(receiver) +
                     "` is not supported [CL-25]");
        }
        fail(e.pos, "E_NAME", display_type(receiver) + " has no method `." + name + "()`");
    }
    if (recv_val.is_numeric_var() && recv_val.quantity && e.method_type_argument &&
        (name == "checked_convert" || name == "round_convert") &&
        infer_ctx_ && !infer_ctx_->vars[find_var(recv_val.infer_var)].float_var) {
        const Type target = resolve_type(*e.method_type_argument);
        if (target.kind == Kind::Int32 || target.kind == Kind::Int64) {
            Type int_qty = number_type(recv_val.unit, true);
            int_qty.kind = target.kind;
            (void)try_unify(int_qty, recv_val, e.args[0].pos);
            recv_val = resolve_type_vars(recv_val);
        }
    }
    if ((recv_val.kind == Kind::Int32 || recv_val.kind == Kind::Int64) &&
        (name == "checked_convert" || name == "round_convert"))
        return check_integer_unit_convert(e, scope, recv_val);
    const Function* selected = receiver_method(target_type, name);
    if (e.method_type_argument && !selected)
        fail(e.pos, "E_NAME", display_type(receiver) + " has no generic method `." + name + "()`");
    if (recv_val.is_numeric_var() && (name == "min" || name == "max" || name == "is_nan" || name == "is_finite")) {
        if (infer_ctx_ && !infer_ctx_->vars[find_var(recv_val.infer_var)].int_only) {
            (void)try_unify(number_type(recv_val.unit, recv_val.quantity), recv_val, e.args[0].pos);
            recv_val = resolve_type_vars(recv_val);
        } else {
            recv_val = materialize_default(recv_val, e.args[0].pos);
        }
    }
    if (recv_val.is_numeric_var() && name == "checked_div") {
        recv_val = materialize_default(recv_val, e.args[0].pos);
    }
    if (name == "checked_div" &&
        (recv_val.kind == Kind::Number || recv_val.kind == Kind::Float32 ||
         recv_val.kind == Kind::Int8 || recv_val.kind == Kind::Int16 ||
         recv_val.kind == Kind::Int32 || recv_val.kind == Kind::Int64 ||
         recv_val.kind == Kind::UInt8 || recv_val.kind == Kind::UInt16 ||
         recv_val.kind == Kind::UInt32 || recv_val.kind == Kind::UInt64 ||
         recv_val.kind == Kind::USize))
        return check_checked_div_method(e, scope, recv_val);
    if (recv_val.kind == Kind::Number && (name == "min" || name == "max" || name == "is_nan" || name == "is_finite"))
        return check_float_method(e, scope, recv_val);
    if (recv_val.kind == Kind::Slice)
        return check_slice_method(e, scope, recv_val);
    if (recv_val.kind == Kind::Struct && recv_val.structure->is_vector() &&
        (name == "len" || name == "is_empty" || name == "push" || name == "pop" || name == "clear" ||
         name == "remove" || name == "swap_remove" || name == "retain" || name == "map" || name == "filter" ||
         name == "fold" || name == "any" || name == "all" || name == "clone"))
        return check_vector_method(e, scope, recv_val);
    if (recv_val.kind == Kind::Channel && (name == "send" || name == "recv")) {
        return check_channel_method(e, scope);
    }
    if (recv_val.kind == Kind::Atomic && (name == "load" || name == "store")) {
        return check_atomic_method(e, scope);
    }
    if (recv_val.kind == Kind::Cell) {
        if (name == "get" || name == "set" || name == "replace" || name == "into_inner")
            return check_cell_method(e, scope);
        if (receiver.is_cell_ref())
            fail(e.pos, "E_TYPE", "a shared Cell reference supports only .get(), .set() and .replace()");
    }
    if (target_type.kind == Kind::Struct && target_type.structure->is_sync()) {
        return check_sync_method(e, scope, receiver, target_type, shared_owner);
    }
    if (selected) {
        const auto& decl = *target_type.structure->decl;
        const bool is_concept_impl = analysis_.concept_impl_methods.contains(selected);
        if (decl.pos.file != e.pos.file) {
            if (!decl.exported || (!selected->exported && !is_concept_impl))
                fail(e.pos, "E_MODULE_PRIVATE", "method `." + name + "()` is private to its defining module");
        } else if (selected->pos.file != e.pos.file && !selected->exported && !is_concept_impl) {
            fail(e.pos, "E_MODULE_PRIVATE", "method `." + name + "()` is private to its defining module");
        }
        const bool fn_callback = is_fn_callback_bound(*selected);
        if (fn_callback && e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "a Fn method infers the callback type from its argument");
        if (selected->uses_receiver_type_parameter && e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "this method uses the receiver's type argument");
        if (selected->type_parameter && !fn_callback && !selected->uses_receiver_type_parameter && !e.method_type_argument)
            fail(e.pos, "E_TYPE", "generic method `." + name + "` requires an explicit type argument");
        if (!selected->type_parameter && e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "method `." + name + "()` does not take a type argument");
        if (selected->type_parameter && in_cell_)
            fail(e.pos, "E_TYPE", "call a generic method from a function in the loaded module");
        std::vector<Type> receiver_type_args;
        if (selected->uses_receiver_type_parameter) {
            if (const auto impl_it = analysis_.impl_method_decl.find(selected);
                impl_it != analysis_.impl_method_decl.end()) {
                if (!match_impl_type_args(*impl_it->second, *target_type.structure, receiver_type_args)) {
                    fail(e.pos, "E_TYPE",
                         "method `." + name + "()` does not match receiver `" + type_text(target_type) + "`");
                }
            } else {
                receiver_type_args = target_type.structure->all_type_arguments();
            }
        }
        const Function& method = fn_callback ? specialize_callback_method(*selected, e, scope) :
            selected->uses_receiver_type_parameter ? specialize_method(*selected, std::move(receiver_type_args), e.pos) :
            e.method_type_argument ? specialize_explicit_method(*selected, *e.method_type_argument, e.extra_method_type_arguments, e.pos) : *selected;
        if (decl.pos.file != e.pos.file)
            require_imported_signature(method, e.pos, "." + name);
        if (shared_owner && (!method.borrowed_receiver() || method.mutable_receiver()))
            fail(e.pos, "E_BORROW", "an Arc payload supports only shared receiver methods");
        const auto invoke = [&](const Type& value) {
            const Type result = check_user_call(e, method, "." + name, scope, nullptr, &value);
            auto& checked = analysis_.exprs.at(&e);
            checked.arc_receiver = shared_owner;
            if (selected->type_parameter) checked.method_template = selected;
            if (shared_owner && (result.is_borrowed() || !result.text_loans.empty()))
                fail(e.pos, "E_BORROW", "a borrow may not escape an Arc receiver method");
            return result;
        };
        if (!method.borrowed_receiver()) {
            if (target.kind == Expr::Kind::Unary && compact(target.text) == "*") {
                if (receiver.is_ref() && !is_copy_type(receiver.referent())) {
                    fail(e.pos, "E_BORROW",
                         "cannot move non-Copy value out of dereference `*" + target.args.front().text +
                             "` to call `." + name + "()`");
                }
                return invoke(receiver.is_ref() ? receiver.referent() : receiver);
            }
            return invoke(receiver);
        }
        Type reference = with_borrow(target_type, method.mutable_receiver() ? Mutability::Mutable : Mutability::Shared);
        if (reference.is_exclusive_borrow()) {
            const Expr& root = place_root(target);
            const auto* owner = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
            if (!owner || !(owner->is_mutable || owner->is_exclusive_borrow()))
                fail(target.pos, "E_BORROW", "a mutable method receiver requires a named var or a mutable receiver field");
            if (in_contract_ && predicate_outer_->find(root.text) == owner)
                fail(target.pos, "E_TYPE", "a contract or assert predicate cannot call a mutable method on an enclosing binding");
        }
        return invoke(reference);
    }
    if (!selected && target_type.kind == Kind::Struct && target_type.structure) {
        const auto& st = *target_type.structure;
        if (const auto fi = st.field_indices.find(field_key(name)); fi != st.field_indices.end()) {
            const Type& fty = st.fields[fi->second];
            if (fty.kind == Kind::FnPtr && fty.fn_sig) {
                if (st.decl->pos.file != e.pos.file) {
                    const std::string what = "field `" + name + "` of `" + spelled(st, e.pos.file) + "`";
                    if (!st.decl->fields.at(fi->second).exported) {
                        fail(e.pos, "E_MODULE_PRIVATE",
                             what + " is private to its module; the module must declare it `export " + name +
                                 ": ...` to let other modules read it");
                    }
                    require_visible(fty, e.pos, what);
                }
                ExprInfo info;
                info.indirect_call = true;
                info.ref_field_call = true;
                info.field_index = fi->second;
                check_fn_ptr_call_args(e, scope, *fty.fn_sig, 1, info);
                info.type = resolve_type_vars(fty.fn_sig->result);
                return record(e, std::move(info));
            }
        }
    }
    if (name == "len" && recv_val.kind == Kind::Array) {
        require_arity(e, "." + name, 0, e.args.size() - 1);
        ExprInfo info;
        info.method = Method::Len;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }
    if (is_option(receiver) && (name == "is_some" || name == "is_none")) {
        require_arity(e, "." + name, 0, e.args.size() - 1);
        ExprInfo info;
        info.method = name == "is_some" ? Method::OptionIsSome : Method::OptionIsNone;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && (name == "is_ok" || name == "is_err")) {
        require_arity(e, "." + name, 0, e.args.size() - 1);
        ExprInfo info;
        info.method = name == "is_ok" ? Method::ResultIsOk : Method::ResultIsErr;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (is_option(receiver) && name == "clone") {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        check_cloneable_type(option_payload(*receiver.struct_info()), e.pos);
        ExprInfo info;
        info.method = Method::OptionClone;
        info.type = struct_type(*receiver.struct_info());
        return record(e, std::move(info));
    }
    if (recv_val.kind == Kind::Phi && name == "clone") {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        check_cloneable_type(phi_inner(recv_val), e.pos, true);
        ExprInfo info;
        info.method = Method::PhiClone;
        info.type = recv_val;
        return record(e, std::move(info));
    }
    if (recv_val.kind == Kind::Secret) {
        if (e.method_type_argument) {
            fail(e.method_type_argument->pos, "E_TYPE",
                 "method `." + name + "()` on `" + type_text(recv_val) + "` does not take a type argument");
        }
        if (name == "ct_eq") {
            require_arity(e, ".ct_eq", 1, e.args.size() - 1);
            const Type other = check_shared_structure_argument(e.args[1], scope);
            if (other.kind == Kind::Never) return record(e, other);
            require_assignable(ref_type(recv_val, Mutability::Shared), other, e.args[1].pos,
                               "argument of `.ct_eq()`");
            ExprInfo info;
            info.method = Method::SecretCtEq;
            info.type = simple_type(Kind::Bool);
            return record(e, std::move(info));
        }
        if (name == "byte_len") {
            require_arity(e, ".byte_len", 0, e.args.size() - 1);
            ExprInfo info;
            info.method = Method::SecretByteLen;
            info.type = simple_type(Kind::Int32);
            return record(e, std::move(info));
        }
        if (name == "is_empty") {
            require_arity(e, ".is_empty", 0, e.args.size() - 1);
            ExprInfo info;
            info.method = Method::SecretIsEmpty;
            info.type = simple_type(Kind::Bool);
            return record(e, std::move(info));
        }
        if (name == "try_mlock") {
            if (in_phi_map_)
                fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot call `.try_mlock()` [CL-72]");
            if (in_contract_)
                fail(e.pos, "E_TYPE", "a contract predicate cannot call `.try_mlock()`");
            require_arity(e, ".try_mlock", 0, e.args.size() - 1);
            ExprInfo info;
            info.method = Method::SecretTryMlock;
            info.type = simple_type(Kind::Bool);
            return record(e, std::move(info));
        }
        if (name == "clone") {
            fail(e.pos, "E_PHI", "Secret<T> cannot be cloned [CL-43]");
        }
        if (name == "reveal" || name == "map") {
            fail(e.pos, "E_PHI",
                 type_text(recv_val) + " cannot be revealed or mapped as plaintext [CL-43]");
        }
        fail(e.pos, "E_PHI",
             type_text(recv_val) + " has no method `." + name +
                 "()`; pinned secrets only support `.ct_eq(&other)`, `.byte_len()`, `.is_empty()`, and `.try_mlock()` [CL-43]");
    }
    if (recv_val.kind == Kind::PatientId && name == "clone") {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        ExprInfo info;
        info.method = Method::Clone;
        info.type = simple_type(Kind::PatientId);
        return record(e, std::move(info));
    }
    if (recv_val.kind == Kind::PatientId && name == "matches") {
        if (e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "method `.matches()` does not take a type argument");
        require_arity(e, ".matches", 1, e.args.size() - 1);
        const Type other = check_shared_structure_argument(e.args[1], scope);
        if (other.kind == Kind::Never) return record(e, other);
        require_assignable(ref_type(simple_type(Kind::PatientId), Mutability::Shared), other, e.args[1].pos,
                           "argument of `.matches()`");
        ExprInfo info;
        info.method = Method::PatientIdMatches;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (recv_val.kind == Kind::PatientId && name == "is_empty") {
        if (e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "method `.is_empty()` does not take a type argument");
        require_arity(e, ".is_empty", 0, e.args.size() - 1);
        ExprInfo info;
        info.method = Method::PatientIdIsEmpty;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (is_terminology_code(recv_val.kind) && name == "as_str") {
        if (e.method_type_argument)
            fail(e.method_type_argument->pos, "E_TYPE", "method `.as_str()` does not take a type argument");
        require_arity(e, ".as_str", 0, e.args.size() - 1);
        ExprInfo info;
        info.method = Method::CodeAsStr;
        info.type = simple_type(Kind::Text);
        return record(e, std::move(info));
    }
    if (recv_val.kind == Kind::Phi && receiver.is_borrowed_value() && (name == "reveal" || name == "map")) {
        fail(e.pos, "E_MOVE",
             "cannot move borrowed " + type_text(receiver) + " into `." + name + "()`; call `.clone()` first");
    }
    if (receiver.is_borrowed_value())
        fail(e.pos, "E_NAME", type_text(receiver) + " has no shared method `." + name + "()`");
    // 명시한 같은 문서용 픽스처에서 가져온 명목 타입과 선택한 함수만 대상이다.
    // 일반 메서드와 지역 타입은 기존 경로로 해석한다.
    if (program_.doc_prelude && receiver.kind == Kind::Struct &&
        receiver.structure->decl->pos.file == *program_.doc_prelude) {
        const auto* selected = modules::selected_member(program_.modules, e.pos.file, name);
        if (selected && selected->kind == LinkedExport::Kind::Function && selected->owner == *program_.doc_prelude) {
            const auto* fn = module_callee(e, name, nullptr);
            return check_user_call(e, *fn, "." + name, scope, nullptr, &receiver);
        }
    }
    if (is_option(receiver) && (name == "is_some" || name == "is_none")) {
        require_arity(e, "." + name, 0, e.args.size() - 1);
        ExprInfo info;
        info.method = name == "is_some" ? Method::OptionIsSome : Method::OptionIsNone;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (is_option(receiver) && name == "unwrap_or") {
        require_arity(e, ".unwrap_or", 1, e.args.size() - 1);
        const Type& inner = receiver.structure->variants.front().fields.front();
        const Type fallback = check_expected(e.args[1], scope, inner);
        require_signature_type(inner, fallback, e.args[1].pos, "Option.unwrap_or fallback");
        ExprInfo info;
        info.method = Method::OptionUnwrapOr;
        info.type = inner;
        return record(e, std::move(info));
    }
    if (is_option(receiver) && name == "and_then") {
        require_arity(e, ".and_then", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Option.and_then requires a synchronous closure with one parameter");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, false);
        const Type& out_type = analysis_.signatures.at(&mapper.body).result;
        if (!is_option(out_type))
            fail(argument.pos, "E_TYPE", "Option.and_then closure must return an Option, got " + type_text(out_type));
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::OptionAndThen;
        info.closure = &mapper;
        info.type = out_type;
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && (name == "is_ok" || name == "is_err")) {
        require_arity(e, "." + name, 0, e.args.size() - 1);
        ExprInfo info;
        info.method = name == "is_ok" ? Method::ResultIsOk : Method::ResultIsErr;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && name == "unwrap_or") {
        require_arity(e, ".unwrap_or", 1, e.args.size() - 1);
        if (receiver.structure->variants.front().fields.empty())
            fail(e.pos, "E_TYPE", "Result<void, E>.unwrap_or is not supported");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const Type fallback = check_expected(e.args[1], scope, inner);
        require_signature_type(inner, fallback, e.args[1].pos, "Result.unwrap_or fallback");
        ExprInfo info;
        info.method = Method::ResultUnwrapOr;
        info.type = inner;
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && name == "and_then") {
        require_arity(e, ".and_then", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Result.and_then requires a synchronous closure with one parameter");
        if (receiver.structure->variants.front().fields.empty())
            fail(e.pos, "E_TYPE", "Result<void, E>.and_then is not supported; use match instead");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const Type& err_type = receiver.structure->variants.at(1).fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, false);
        const Type& out_type = analysis_.signatures.at(&mapper.body).result;
        if (!is_checked_result(out_type))
            fail(argument.pos, "E_TYPE", "Result.and_then closure must return a Result, got " + type_text(out_type));
        require_signature_type(err_type, result_error_type(*out_type.structure), argument.pos,
                               "Result.and_then error type");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::ResultAndThen;
        info.closure = &mapper;
        info.type = out_type;
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && name == "map_err") {
        require_arity(e, ".map_err", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Result.map_err requires a synchronous closure with one parameter");
        const Type ok_type = receiver.structure->variants.front().fields.empty()
            ? void_type() : receiver.structure->variants.front().fields.front();
        const Type& err_type = receiver.structure->variants.at(1).fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &err_type, false);
        const Type& out_err = analysis_.signatures.at(&mapper.body).result;
        if (out_err.kind == Kind::Void || out_err.kind == Kind::Never)
            fail(argument.pos, "E_TYPE", "Result.map_err closure must return a value");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::ResultMapErr;
        info.closure = &mapper;
        info.type = struct_type(*explicit_result(ok_type, out_err, e.pos));
        return record(e, std::move(info));
    }
    if (is_option(receiver) && name == "map") {
        require_arity(e, ".map", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Option.map requires a synchronous closure with one parameter");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, false);
        const Type& out_inner = analysis_.signatures.at(&mapper.body).result;
        if (!storable_option_payload(out_inner))
            fail(argument.pos, "E_TYPE", "Option.map closure must return a storable value");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::OptionMap;
        info.closure = &mapper;
        info.type = struct_type(option_type(out_inner, e.pos));
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && name == "map") {
        require_arity(e, ".map", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Result.map requires a synchronous closure with one parameter");
        if (receiver.structure->variants.front().fields.empty())
            fail(e.pos, "E_TYPE", "Result<void, E>.map is not supported; use match instead");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const Type& err_type = receiver.structure->variants.at(1).fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, false);
        const Type& out_inner = analysis_.signatures.at(&mapper.body).result;
        if (out_inner.kind == Kind::Void || out_inner.kind == Kind::Never)
            fail(argument.pos, "E_TYPE", "Result.map closure must return a value");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::ResultMap;
        info.closure = &mapper;
        info.type = struct_type(*explicit_result(out_inner, err_type, e.pos));
        return record(e, std::move(info));
    }
    if (is_checked_result(receiver) && name == "map_or") {
        require_arity(e, ".map_or", 2, e.args.size() - 1);
        if (receiver.structure->variants.front().fields.empty())
            fail(e.pos, "E_TYPE", "Result<void, E>.map_or is not supported; use match instead");
        const auto& argument = e.args[2];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Result.map_or requires a synchronous closure with one parameter");
        const Type& inner = receiver.structure->variants.front().fields.front();
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, false);
        const Type& out_type = analysis_.signatures.at(&mapper.body).result;
        if (out_type.kind == Kind::Void || out_type.kind == Kind::Never)
            fail(argument.pos, "E_TYPE", "Result.map_or closure must return a value");
        const Type fallback = check_expected(e.args[1], scope, out_type);
        require_signature_type(out_type, fallback, e.args[1].pos, "Result.map_or default");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        ExprInfo info;
        info.method = Method::ResultMapOr;
        info.closure = &mapper;
        info.type = out_type;
        info.predicate_call = in_contract_;
        return record(e, std::move(info));
    }
    if (receiver.kind == Kind::Phi && name == "map") {
        require_arity(e, ".map", 1, e.args.size() - 1);
        const auto& argument = e.args[1];
        if (argument.kind != Expr::Kind::Closure || argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Phi.map requires a synchronous closure with one parameter");
        const Type inner = phi_inner(receiver);
        const ClosureInfo& mapper = check_closure(argument, scope, nullptr, &inner, true);
        const Type& out_inner = analysis_.signatures.at(&mapper.body).result;
        if (out_inner.kind == Kind::Void || out_inner.kind == Kind::Never)
            fail(argument.pos, "E_TYPE", "Phi.map closure must return a value");
        if (out_inner.kind == Kind::Phi)
            fail(argument.pos, "E_TYPE", "nested Phi<Phi<...>> is not allowed");
        if (contains_secret(out_inner))
            fail(argument.pos, "E_PHI", "Phi.map closure cannot wrap Secret<T> inside Phi [CL-43]");
        if (leaf_type(out_inner).kind == Kind::Closure)
            fail(argument.pos, "E_TYPE", "Phi.map closure cannot return a closure");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &mapper;
        closure_info.closure = &mapper;
        record(argument, std::move(closure_info));
        note_call(mapper.body, e.pos);
        if (current_function_) phi_map_effects_.insert(current_function_);
        ExprInfo info;
        info.method = Method::PhiMap;
        info.closure = &mapper;
        info.type = phi_type(out_inner);
        return record(e, std::move(info));
    }
    std::vector<Type> args;
    args.reserve(e.args.size() - 1);
    bool recovered_async_borrow = false;
    for (std::size_t i = 1; i < e.args.size(); ++i) {
        const Expr& arg = e.args[i];
        try {
            args.push_back(check_expr(arg, scope));
        } catch (const Diagnostic& d) {
            if (arg.kind == Expr::Kind::Closure && arg.closure_async && d.code == "E_BORROW" &&
                prefix_diagnostics_.size() < local_body_recovery_limit_) {
                prefix_diagnostics_.push_back(d);
                sort_body_diagnostics_ = true;
                const Type never = simple_type(Kind::Never);
                record(arg, never);
                args.push_back(never);
                recovered_async_borrow = true;
                continue;
            }
            throw;
        }
    }
    if (recovered_async_borrow) return record(e, simple_type(Kind::Never));
    ExprInfo info;

    if (receiver.kind == Kind::Never) return record(e, receiver);
    if (name == "clone") {
        require_arity(e, "." + name, 0, args.size());
        if (receiver.kind == Kind::Text && receiver.owned_text)
            return check_owned_text_copy(e, receiver);
        if (is_owned(receiver)) fail(e.pos, "E_MOVE", "cannot clone move-only " + type_text(receiver));
        info.method = Method::Clone;
        info.type = receiver;
        return record(e, std::move(info));
    }

    if (name == "len" && receiver.kind == Kind::Array) {
        // 길이만 보고하므로 보호된 원소에도 허용된다.
        require_arity(e, "." + name, 0, args.size());
        info.method = Method::Len;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }

    if (name == "distance" && receiver.kind == Kind::Point) {
        require_arity(e, "." + name, 1, args.size());
        const Type& other = args[0];
        if (other.kind == Kind::Point && other.frame != receiver.frame) {
            fail(e.args[1].pos, "E_SPACE",
                 "cannot measure distance between " + type_text(receiver) + " and " +
                     type_text(other) + frame_change(other.frame, receiver.frame,
                         "; transform one point explicitly first", ", e.g. "));
        }
        require_assignable(receiver, other, e.args[1].pos, "argument of `.distance()`");
        info.method = Method::Distance;
        info.type = number_type(mm_, true);
        return record(e, std::move(info));
    }

    if (receiver.kind == Kind::Phi && name == "reveal") {
        if (in_phi_map_) fail(e.pos, "E_PHI", "Phi.map closure must be pure and cannot call `.reveal()` [CL-72]");
        if (in_contract_) fail(e.pos, "E_TYPE", "a contract predicate cannot call `.reveal()`");
        require_arity(e, ".reveal", 1, args.size());
        require_assignable(simple_type(Kind::Text), args[0], e.args[1].pos, "audit reason for `.reveal()`");
        if (e.args.size() > 1 && e.args[1].kind == Expr::Kind::String) {
            if (const char* err = salus::validate_phi_reveal_reason(e.args[1].text)) {
                fail(e.args[1].pos, "E_PHI", err);
            }
        }
        if (current_function_) phi_reveal_effects_.insert(current_function_);
        info.method = Method::PhiReveal;
        info.type = phi_inner(receiver);
        return record(e, std::move(info));
    }

    if (is_protected(receiver)) {
        fail(e.pos, "E_PHI",
             type_text(receiver) + " has no method `." + name +
                 "()`; protected patient data cannot be extracted or inspected, only cloned");
    }
    if (name == "into") {
        require_arity(e, ".into", 0, args.size());
        if (receiver.is_text() && !receiver.is_owned_text()) {
            if (!expect || !expect->is_owned_text())
                fail(e.pos, "E_TYPE", ".into() on str needs an expected String type");
            return check_owned_text_copy(e, receiver);
        }
        if (!expect || expect->kind != Kind::Int64 || expect->quantity)
            fail(e.pos, "E_TYPE", ".into() needs an expected i64 type");
        const Type concrete_recv = materialize_default(receiver, e.args[0].pos);
        if (!widens_to_i64(concrete_recv.kind) || concrete_recv.quantity)
            fail(e.pos, "E_TYPE", "cannot convert " + type_text(concrete_recv) + " to i64 with .into() without losing values");
        info.type = *expect;
        info.method = Method::Into;
        return record(e, std::move(info));
    }
    fail(e.pos, "E_NAME", display_type(receiver) + " has no method `." + name + "()`");
    }();
    if (box_deref_depth > 0) {
        const auto it = analysis_.exprs.find(&e);
        if (it != analysis_.exprs.end()) it->second.box_deref_depth = box_deref_depth;
    }
    return result;
}

void Checker::check_cloneable_type(const Type& t, Position pos, bool phi_context,
                                    std::unordered_set<const StructInfo*>* seen) {
    if (t.kind == Kind::Secret || contains_secret(t)) {
        fail(pos, "E_PHI", "cannot clone `" + type_text(t) + "` because `Secret<T>` is non-cloneable [CL-43]");
    }
    if (t.kind == Kind::PatientId) return;
    if (t.kind == Kind::Phi) {
        check_cloneable_type(phi_inner(t), pos, true, seen);
        return;
    }
    if (!is_owned(t) || (t.kind == Kind::Text && t.owned_text) || is_arc(t)) return;
    if (t.kind == Kind::Array && t.element) {
        check_cloneable_type(*t.element, pos, phi_context, seen);
        return;
    }
    if (t.kind == Kind::Struct && t.structure) {
        std::unordered_set<const StructInfo*> local_seen;
        if (!seen) seen = &local_seen;
        if (!seen->insert(t.structure).second) return;
        struct SeenPop {
            std::unordered_set<const StructInfo*>& set;
            const StructInfo* key;
            ~SeenPop() { set.erase(key); }
        } pop_guard{*seen, t.structure};
        if (t.structure->is_box()) {
            check_cloneable_type(box_payload(t), pos, phi_context, seen);
            return;
        }
        if (const Type* vec_elem = t.structure->vector_element()) {
            check_cloneable_type(*vec_elem, pos, phi_context, seen);
            return;
        }
        if (is_option(t)) {
            check_cloneable_type(option_payload(*t.structure), pos, phi_context, seen);
            return;
        }
        if (is_checked_result(t)) {
            check_cloneable_type(result_success_type(*t.structure), pos, phi_context, seen);
            check_cloneable_type(result_error_type(*t.structure), pos, phi_context, seen);
            return;
        }
        if (t.structure->is_tuple()) {
            for (const Type& f : t.structure->fields) {
                check_cloneable_type(f, pos, phi_context, seen);
            }
            return;
        }
        const Function* clone_fn = receiver_method(t, "clone");
        if (!clone_fn || !clone_fn->borrowed_receiver() || clone_fn->mutable_receiver() ||
            clone_fn->params.size() != 1) {
            fail(pos, "E_MOVE", "cannot clone elements of type `" + type_text(t) + "`");
        }
        if (clone_fn->is_async) {
            fail(pos, "E_TYPE", "`.clone()` on `" + type_text(t) + "` cannot be `async`");
        }
        const bool is_concept_impl = analysis_.concept_impl_methods.contains(clone_fn);
        const bool foreign_decl_private =
            t.structure->decl->pos.file != pos.file &&
            (!t.structure->decl->exported || (!clone_fn->exported && !is_concept_impl));
        const bool foreign_method_private =
            t.structure->decl->pos.file == pos.file &&
            clone_fn->pos.file != pos.file && !clone_fn->exported && !is_concept_impl;
        if (foreign_decl_private || foreign_method_private) {
            fail(pos, "E_MODULE_PRIVATE",
                 "method `.clone()` on `" + type_text(t) + "` is private to its defining module");
        }
        const Function* chosen = clone_fn;
        if (clone_fn->type_parameter) {
            if (!clone_fn->uses_receiver_type_parameter) {
                fail(pos, "E_MOVE", "cannot clone elements of type `" + type_text(t) + "`");
            }
            std::vector<Type> type_args;
            if (const auto impl_it = analysis_.impl_method_decl.find(clone_fn);
                impl_it != analysis_.impl_method_decl.end()) {
                if (!match_impl_type_args(*impl_it->second, *t.structure, type_args)) {
                    fail(pos, "E_MOVE", "cannot clone elements of type `" + type_text(t) + "`");
                }
            } else {
                type_args = t.structure->all_type_arguments();
            }
            chosen = &specialize_method(*clone_fn, std::move(type_args), pos);
        }
        const auto sig_it = analysis_.signatures.find(chosen);
        if (sig_it == analysis_.signatures.end() || !same_type(sig_it->second.result, t)) {
            fail(pos, "E_MOVE", "`.clone()` on `" + type_text(t) + "` must return `" + type_text(t) + "`");
        }
        if (phi_context) {
            restricted_calls_.push_back({pos, chosen, "Phi.clone", chosen->name});
        }
        note_call(*chosen, pos);
        analysis_.element_clone_methods[t.structure] = chosen;
        return;
    }
    fail(pos, "E_MOVE", "cannot clone elements of type `" + type_text(t) + "`");
}

Type Checker::check_slice_method(const Expr& e, const Scope& scope, const Type& slice) {
    if (!slice.element) fail(e.pos, "E_TYPE", "malformed slice type");
    const Type& element = *slice.element;
    ExprInfo info;
    if (e.text == "len") {
        require_arity(e, ".len", 0, e.args.size() - 1);
        info.method = Method::SliceLen;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }
    if (e.text == "is_empty") {
        require_arity(e, ".is_empty", 0, e.args.size() - 1);
        info.method = Method::SliceIsEmpty;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (e.text == "get") {
        require_arity(e, ".get", 1, e.args.size() - 1);
        if (is_owned(element))
            fail(e.pos, "E_TYPE", "slice `.get()` requires a Copy element type; use `slice[i]` for non-Copy elements");
        const Type idx = check_expected(e.args[1], scope, simple_type(Kind::Int32));
        require_assignable(simple_type(Kind::Int32), idx, e.args[1].pos, "slice index");
        info.method = Method::SliceGet;
        info.type = idx.kind == Kind::Never ? simple_type(Kind::Never)
                                            : struct_type(option_type(element, e.pos));
        return record(e, std::move(info));
    }
    if (e.text == "first" || e.text == "last") {
        require_arity(e, "." + e.text, 0, e.args.size() - 1);
        if (is_owned(element))
            fail(e.pos, "E_TYPE", "slice `." + e.text + "()` requires a Copy element type; use `slice[i]` for non-Copy elements");
        info.method = e.text == "first" ? Method::SliceFirst : Method::SliceLast;
        info.type = struct_type(option_type(element, e.pos));
        return record(e, std::move(info));
    }
    fail(e.pos, "E_NAME",
         type_text(slice) + " has no method `." + e.text +
             "()`; slice methods are .len(), .is_empty(), .get(index), .first(), and .last()");
}

Type Checker::check_vector_method(const Expr& e, const Scope& scope, const Type& vector) {
    ExprInfo info;
    if (e.text == "clone") {
        require_arity(e, ".clone", 0, e.args.size() - 1);
        check_cloneable_type(*vector.structure->vector_element(), e.pos);
        info.method = Method::VecClone;
        info.type = struct_type(*vector.structure);
        return record(e, std::move(info));
    }
    if (e.text == "len") {
        require_arity(e, ".len", 0, e.args.size() - 1);
        info.method = Method::VecLen;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }
    if (e.text == "is_empty") {
        require_arity(e, ".is_empty", 0, e.args.size() - 1);
        info.method = Method::VecIsEmpty;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (e.text == "any" || e.text == "all") {
        require_arity(e, "." + e.text, 1, e.args.size() - 1);
        const Type& element = *vector.structure->vector_element();
        if (is_owned(element))
            fail(e.pos, "E_MOVE", "Vec." + e.text + " currently requires a Copy element type");
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Vec." + e.text + " requires a synchronous closure with one parameter");
        const ClosureInfo& cb = check_closure(argument, scope, &element);
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &cb;
        closure_info.closure = &cb;
        record(argument, std::move(closure_info));
        note_call(cb.body, e.pos);
        info.method = e.text == "any" ? Method::VecAny : Method::VecAll;
        info.closure = &cb;
        info.type = simple_type(Kind::Bool);
        return record(e, std::move(info));
    }
    if (e.text == "fold") {
        require_arity(e, ".fold", 2, e.args.size() - 1);
        const Type& element = *vector.structure->vector_element();
        if (is_owned(element))
            fail(e.pos, "E_MOVE", "Vec.fold currently requires a Copy element type");
        const Type init_type = check_expr(e.args[1], scope);
        if (init_type.kind == Kind::Void || init_type.kind == Kind::Never)
            fail(e.args[1].pos, "E_TYPE", "Vec.fold initial accumulator must be a value");
        if (is_owned(init_type))
            fail(e.args[1].pos, "E_MOVE", "Vec.fold accumulator currently requires a Copy type");
        const auto& argument = e.args[2];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 2)
            fail(argument.pos, "E_TYPE", "Vec.fold requires a synchronous closure with two parameters (acc, elem)");
        const ClosureInfo& cb = check_closure(argument, scope, nullptr, &init_type, false, &element);
        const Type out_type = resolve_type_vars(analysis_.signatures.at(&cb.body).result);
        const Type resolved_init = resolve_type_vars(init_type);
        require_signature_type(resolved_init, out_type, argument.pos, "Vec.fold accumulator");
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &cb;
        closure_info.closure = &cb;
        record(argument, std::move(closure_info));
        note_call(cb.body, e.pos);
        info.method = Method::VecFold;
        info.closure = &cb;
        info.type = resolve_type_vars(resolved_init);
        return record(e, std::move(info));
    }
    if (e.text == "map" || e.text == "filter") {
        const bool is_filter = e.text == "filter";
        require_arity(e, "." + e.text, 1, e.args.size() - 1);
        const Type& element = *vector.structure->vector_element();
        if (is_owned(element))
            fail(e.pos, "E_MOVE", "Vec." + e.text + " currently requires a Copy element type");
        const auto& argument = e.args[1];
        if ((argument.kind != Expr::Kind::Closure && argument.kind != Expr::Kind::MoveClosure) ||
            argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Vec." + e.text + " requires a synchronous closure with one parameter");
        const ClosureInfo& cb = is_filter
            ? check_closure(argument, scope, &element)
            : check_closure(argument, scope, nullptr, &element, false);
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &cb;
        closure_info.closure = &cb;
        record(argument, std::move(closure_info));
        note_call(cb.body, e.pos);
        info.method = is_filter ? Method::VecFilter : Method::VecMap;
        info.closure = &cb;
        if (is_filter) {
            info.type = struct_type(*vector.structure);
        } else {
            const Type& out_inner = analysis_.signatures.at(&cb.body).result;
            if (out_inner.kind == Kind::Void || out_inner.kind == Kind::Never)
                fail(argument.pos, "E_TYPE", "Vec.map closure must return a value");
            info.type = struct_type(*vector_type_of(out_inner, e.pos));
        }
        return record(e, std::move(info));
    }
    const bool remove = e.text == "remove";
    const bool swap_remove = e.text == "swap_remove";
    const bool pop = e.text == "pop";
    const bool clear = e.text == "clear";
    require_arity(e, "." + e.text, (pop || clear) ? 0 : 1, e.args.size() - 1);
    const Expr& target = e.args.front();
    const Expr& root = place_root(target);
    const auto* binding = root.kind == Expr::Kind::Name ? scope.find(root.text) : nullptr;
    if (vector_loan_) {
        const VectorLoan place = vector_place(target, scope);
        for (auto* loan = vector_loan_; loan; loan = loan->outer) {
            if (place.root == loan->root && place.fields == loan->fields)
                fail(target.pos, "E_BORROW", "cannot change a Vec while it is borrowed for iteration");
        }
    }
    if (binding && binding->is_borrowed_value() && !binding->is_exclusive_borrow()) {
        if (e.text == "retain")
            fail(target.pos, "E_BORROW", "cannot retain Vec elements through a shared structure reference");
        if (remove || swap_remove)
            fail(target.pos, "E_BORROW", "cannot remove from a Vec through a shared structure reference");
        if (e.text == "push")
            fail(target.pos, "E_BORROW", "cannot push into a Vec through a shared structure parameter");
        fail(target.pos, "E_BORROW", "cannot mutate a Vec through a shared structure reference");
    }
    if (!binding || !(binding->is_mutable || binding->is_exclusive_borrow()))
        fail(target.pos, "E_TYPE", "Vec." + e.text + " requires a named var or a field of a named var");
    if (in_contract_ && predicate_outer_->find(root.text) == binding)
        fail(target.pos, "E_TYPE", "a contract or assert predicate cannot change an enclosing Vec");
    const Type& element = *vector.structure->vector_element();
    note_drops(element, e.pos);
    if (pop) {
        if (!storable_option_payload(element))
            fail(e.pos, "E_TYPE", "Vec.pop requires an Option-storable element type");
        info.method = Method::VecPop;
        info.type = struct_type(option_type(element, e.pos));
        return record(e, std::move(info));
    }
    if (clear) {
        info.method = Method::VecClear;
        info.type = void_type();
        return record(e, std::move(info));
    }
    const auto& argument = e.args[1];
    if (e.text == "retain") {
        if (argument.kind != Expr::Kind::Closure || argument.closure_async || argument.params.size() != 1)
            fail(argument.pos, "E_TYPE", "Vec.retain requires a non-capturing closure with one parameter");
        const ClosureInfo& predicate = check_closure(argument, scope, &element);
        ExprInfo closure_info;
        closure_info.type = simple_type(Kind::Closure);
        closure_info.type.closure = &predicate;
        closure_info.closure = &predicate;
        record(argument, std::move(closure_info));
        note_call(predicate.body, e.pos);
        info.method = Method::VecRetain;
        info.closure = &predicate;
        info.predicate_call = in_contract_;
        return record(e, std::move(info));
    }
    if (remove || swap_remove) {
        const Type index = simple_type(Kind::Int32);
        require_signature_type(index, check_expected(argument, scope, index), argument.pos, "Vec." + e.text + " index");
        info.method = swap_remove ? Method::VecSwapRemove : Method::VecRemove;
        info.type = element;
        return record(e, std::move(info));
    }
    const Type value = check_expected(argument, scope, element);
    require_storable_text(value, argument.pos);
    require_signature_type(element, value, argument.pos, "argument of `.push()`");
    if (element.kind == Kind::Number && value.quantity && !element.quantity)
        fail(argument.pos, "E_UNIT", "Vec element type must retain its dimensionless unit; declare Vec<f64[1]>");
    info.method = Method::VecPush;
    return record(e, std::move(info));
}

void Checker::require_task_context(Position pos, const std::string& what) {
    if (in_contract_) {
        fail(pos, "E_TYPE", "a contract or assert predicate cannot use " + what);
    }
    const Function& fn = *current_function_;
    if (fn.parameter_default)
        fail(pos, "E_TYPE", "a parameter default expression cannot use " + what);
    if (!fn.name.empty() && fn.name.front() == '~') {
        fail(pos, "E_TYPE", "a destructor cannot use " + what);
    }
    if (!fn.is_async) {
        fail(pos, "E_TYPE",
             what + " is only available in an async function; declare `async fn " + fn.name + "`");
    }
    note_task_effect();
}

Type Checker::check_await(const Expr& e, const Scope& scope) {
    if (e.args.size() != 1) fail(e.pos, "E_TYPE", "malformed `.await` expression");
    require_task_context(e.pos, "`.await`");
    const Expr& operand = e.args[0];
    const Type t = check_operand(operand, scope);
    if (t.kind == Kind::Struct && t.structure->owned_future()) {
        ExprInfo awaited;
        awaited.closure = t.structure->owned_future();
        awaited.callee = &awaited.closure->body;
        awaited.type = analysis_.signatures.at(awaited.callee).result;
        note_call(*awaited.callee, e.pos, "awaited async move block");
        return record(e, std::move(awaited));
    }
    if (t.kind != Kind::Never) {
        const ExprInfo& inner = analysis_.exprs.at(&operand);
        const bool awaitable =
            ((operand.kind == Expr::Kind::Call || operand.kind == Expr::Kind::Method) &&
             inner.callee != nullptr && inner.callee->is_async) ||
            (operand.kind == Expr::Kind::Call &&
             (inner.builtin == Builtin::SleepUntil || inner.builtin == Builtin::TaskSupervise)) ||
            (operand.kind == Expr::Kind::Method &&
             (inner.method == Method::ChannelSend || inner.method == Method::ChannelRecv ||
              inner.method == Method::NextJob)) ||
            operand.kind == Expr::Kind::Scope || operand.kind == Expr::Kind::Timeout;
        if (!awaitable && operand.kind == Expr::Kind::Call && inner.builtin == Builtin::ClockNow) {
            fail(e.pos, "E_TYPE",
                 "`time::now()` reads the clock immediately and returns i32; remove the `.await`");
        }
        if (!awaitable) {
            fail(e.pos, "E_TYPE",
                 "`.await` applies only to an owned future, a call of an async function or method, a channel `.send(value)` or "
                 "`.recv()`, a scope's `.join_next()`, `time::sleep_until(deadline)`, `task::scope(...)` or "
                 "`task::timeout_at(...)`");
        }
    }
    return record(e, t);
}

Type Checker::check_scope(const Expr& e, const Scope& scope) {
    if (immediate_ != &e) {
        fail(e.pos, "E_TYPE",
             "`task::scope(...)` must be awaited directly: write `task::scope(async |" + e.text +
                 "| { ... }).await`");
    }
    require_task_context(e.pos, "`task::scope`");
    if (e.args.size() != 1 || e.args[0].kind != Expr::Kind::Block) {
        fail(e.pos, "E_TYPE", "malformed `task::scope` expression");
    }
    check_scope_body(e, e.args[0], scope, "task::scope");
    return record(e, void_type());
}

void Checker::check_scope_body(const Expr& e, const Expr& block, const Scope& scope, const char* what) {
    const LoopTarget boundary(loop_break_, nullptr);
    Scope binder{&scope, {}};
    binder.locals.emplace(e.text, simple_type(Kind::TaskScope));
    ++scope_depth_;
    const Type body = check_expr(block, binder);
    --scope_depth_;
    if (body.kind != Kind::Void && body.kind != Kind::Never) {
        const Position at = !block.body.empty() && block.body.back().kind == Statement::Kind::Tail
                                ? single_value(block.body.back()).pos
                                : block.pos;
        fail(at, "E_TYPE",
             std::string("a `") + what + "` body returns void but this produces " + type_text(body) +
                 "; end the final expression with `;`");
    }
}

Type Checker::check_timeout(const Expr& e, const Scope& scope) {
    if (immediate_ != &e) {
        fail(e.pos, "E_TYPE",
             "`task::timeout_at(...)` must be awaited directly: write `task::timeout_at(deadline, "
             "async |" + e.text + "| { ... }).await`, which yields a bool");
    }
    require_task_context(e.pos, "`task::timeout_at`");
    if (e.args.size() != 2 || e.args[1].kind != Expr::Kind::Block) {
        fail(e.pos, "E_TYPE", "malformed `task::timeout_at` expression");
    }
    const Expr& deadline = e.args[0];
    const Type i32 = simple_type(Kind::Int32);
    const Type when = check_expected(deadline, scope, i32);
    require_assignable(i32, when, deadline.pos, "deadline of `task::timeout_at`");
    check_scope_body(e, e.args[1], scope, "task::timeout_at");
    return record(e, when.kind == Kind::Never ? when : simple_type(Kind::Bool));
}

Type Checker::check_sync_method(const Expr& e, const Scope& scope, const Type& receiver,
                                    const Type& target_type, bool shared_owner) {
    const std::string& name = e.text;
    const auto sk = target_type.structure->sync_kind();
    const Type& payload = *target_type.structure->sync_payload();
    ExprInfo info;
    info.arc_receiver = shared_owner;
    const auto reject_pure_lock = [&](const char* what) {
        if (in_phi_map_) fail(e.pos, "E_PHI", std::string("Phi.map closure must be pure and cannot ") + what + " [CL-72]");
        if (in_contract_) fail(e.pos, "E_TYPE", std::string("a contract or assert predicate cannot ") + what);
        if (current_function_) cell_writes_.insert(current_function_);
    };
    if (sk == SyncKind::Mutex || sk == SyncKind::RwLock) {
        const bool is_mtx = sk == SyncKind::Mutex;
        if (name == "is_poisoned" || name == "clear_poison" || name == "into_inner") {
            require_arity(e, "." + name, 0, e.args.size() - 1);
            if (name == "is_poisoned") {
                info.method = is_mtx ? Method::MutexIsPoisoned : Method::RwLockIsPoisoned;
                info.type = simple_type(Kind::Bool);
                return record(e, std::move(info));
            }
            if (name == "clear_poison") {
                reject_pure_lock(is_mtx ? "modify a Mutex" : "modify an RwLock");
                info.method = is_mtx ? Method::MutexClearPoison : Method::RwLockClearPoison;
                info.type = void_type();
                return record(e, std::move(info));
            }
            if (shared_owner || receiver.is_borrowed_value())
                fail(e.pos, "E_BORROW", "cannot move out of a shared lock handle with .into_inner()");
            info.method = is_mtx ? Method::MutexIntoInner : Method::RwLockIntoInner;
            info.type = struct_type(*explicit_result(payload, lock_error_type(), e.pos));
            note_drops(info.type, e.pos);
            return record(e, std::move(info));
        }
        if (is_mtx && (name == "lock" || name == "try_lock")) {
            require_arity(e, "." + name, 0, e.args.size() - 1);
            reject_pure_lock("lock a Mutex");
            info.method = name == "lock" ? Method::MutexLock : Method::MutexTryLock;
            info.type = struct_type(*explicit_result(struct_type(mutex_guard_type(payload, e.pos)),
                                                     lock_error_type(), e.pos));
            note_drops(info.type, e.pos);
            return record(e, std::move(info));
        }
        if (!is_mtx && (name == "read" || name == "try_read" || name == "write" || name == "try_write")) {
            require_arity(e, "." + name, 0, e.args.size() - 1);
            reject_pure_lock("lock an RwLock");
            const bool write = name == "write" || name == "try_write";
            info.method = name == "read" ? Method::RwLockRead :
                          name == "try_read" ? Method::RwLockTryRead :
                          name == "write" ? Method::RwLockWrite : Method::RwLockTryWrite;
            const StructInfo& guard = write ? rwlock_write_guard_type(payload, e.pos)
                                            : rwlock_read_guard_type(payload, e.pos);
            info.type = struct_type(*explicit_result(struct_type(guard), lock_error_type(), e.pos));
            note_drops(info.type, e.pos);
            return record(e, std::move(info));
        }
        fail(e.pos, "E_NAME", type_text(target_type) + " has no method `." + name + "()`");
    }
    if (shared_owner) fail(e.pos, "E_BORROW", "Arc cannot wrap a lock guard");
    if (name == "get") {
        require_arity(e, ".get", 0, e.args.size() - 1);
        if (is_owned(payload)) {
            fail(e.pos, "E_MOVE",
                 sk == SyncKind::RwLockReadGuard
                     ? "cannot copy move-only " + type_text(payload) + " out of RwLockReadGuard"
                     : "cannot copy move-only " + type_text(payload) + " from a lock guard; use .replace(...)");
        }
        info.method = Method::GuardGet;
        info.type = payload;
        return record(e, std::move(info));
    }
    if (name == "set" || name == "replace") {
        if (sk == SyncKind::RwLockReadGuard)
            fail(e.pos, "E_BORROW", "cannot mutate through an RwLockReadGuard");
        require_arity(e, "." + name, 1, e.args.size() - 1);
        reject_pure_lock("modify a lock guard");
        const Type t = check_expected(e.args[1], scope, payload);
        require_storable_text(t, e.args[1].pos);
        require_signature_type(payload, t, e.args[1].pos, "value stored in lock guard");
        note_drops(payload, e.pos);
        info.method = name == "replace" ? Method::GuardReplace : Method::GuardSet;
        info.type = name == "replace" ? payload : void_type();
        return record(e, std::move(info));
    }
    fail(e.pos, "E_NAME", type_text(target_type) + " has no method `." + name + "()`");
}

Type Checker::check_channel_method(const Expr& e, const Scope& scope) {
    const std::string& name = e.text;
    const Type recv_type = analysis_.exprs.at(&e.args.front()).type;
    const Type element = channel_element(recv_type);
    if (immediate_ != &e) {
        fail(e.pos, "E_TYPE",
             "channel `." + name + "(...)` must be awaited directly, e.g. `channel." + name +
                 (name == "send" ? "(value)" : "()") + ".await`");
    }
    ExprInfo info;
    if (name == "send") {
        require_arity(e, ".send", 1, e.args.size() - 1);
        const Type t = check_expected(e.args[1], scope, element);
        require_storable_text(t, e.args[1].pos);
        require_signature_type(element, t, e.args[1].pos, "value sent on " + type_text(recv_type));
        note_drops(element, e.pos);
        info.method = Method::ChannelSend;
        info.type = void_type();
    } else {
        require_arity(e, ".recv", 0, e.args.size() - 1);
        note_drops(element, e.pos);
        info.method = Method::ChannelRecv;
        info.type = element;
    }
    note_task_effect();
    return record(e, std::move(info));
}

Type Checker::check_scope_method(const Expr& e, const Scope& scope, const Type& binder) {
    const std::string& scope_name = e.args[0].text;
    record(e.args[0], binder);
    if (e.text == "join_next") {
        require_task_context(e.pos, "`.join_next()`");
        require_arity(e, ".join_next", 0, e.args.size() - 1);
        if (immediate_ != &e)
            fail(e.pos, "E_TYPE", "collect a CPU job with `" + scope_name + ".join_next().await`");
        ExprInfo info;
        info.method = Method::NextJob;
        info.type = simple_type(Kind::Int32);
        return record(e, std::move(info));
    }
    const bool job = e.text == "spawn_parallel";
    if (e.text != "spawn" && !job) {
        fail(e.pos, "E_TYPE",
             "task scope `" + scope_name + "` has no method `." + e.text +
                 "()`; use `.spawn(...)`, `.spawn_parallel(...)` or `.join_next().await`");
    }
    require_task_context(e.pos, "`." + e.text + "(...)`");
    require_positional(e, "." + e.text);
    if (job && e.args.size() > 3)
        fail(e.pos, "E_TYPE", "`.spawn_parallel` accepts a CPU job and one optional task::Priority");
    if (!job || e.args.size() != 3) require_arity(e, "." + e.text, 1, e.args.size() - 1);
    const Expr& task = e.args[1];
    if (task.kind != Expr::Kind::Call) {
        if (!job && task.kind == Expr::Kind::Method && !task.args.empty()) {
            struct ResetImmediate {
                const Expr*& slot;
                const Expr* saved;
                explicit ResetImmediate(const Expr*& s) : slot(s), saved(s) { slot = nullptr; }
                ~ResetImmediate() { slot = saved; }
            } reset_immediate{immediate_};
            try { check_expr(task, scope); }
            catch (const Diagnostic& d) {
                if (d.code == "E_BORROW") throw;
            }
        }
        if (job) fail(task.pos, "E_TYPE", "a CPU job needs a direct call of a synchronous function returning i32");
        fail(task.pos, "E_TYPE",
             "`.spawn` needs a direct call of an async function returning void, e.g. `" + scope_name +
                 ".spawn(worker(channel))`");
    }
    {
        struct ScopedSpawnGuard {
            const Expr*& slot;
            const Expr* saved;
            ScopedSpawnGuard(const Expr*& s, const Expr* next) : slot(s), saved(std::exchange(s, next)) {}
            ~ScopedSpawnGuard() { slot = saved; }
        } scoped_spawn_guard{scoped_spawn_call_, job ? nullptr : &task};
        check_operand(task, scope);
    }
    const ExprInfo& inner = analysis_.exprs.at(&task);
    if (inner.closure) fail(task.pos, "E_TYPE", inner.closure->body.local
                           ? "a local closure cannot be submitted as a task"
                           : "a local move closure cannot be submitted as a task");
    if (job) {
        if (!inner.callee || inner.callee->is_async || inner.type.kind != Kind::Int32 || inner.type.quantity)
            fail(task.pos, "E_TYPE", "a CPU job needs a synchronous Salus function returning i32");
        restricted_calls_.push_back({task.pos, inner.callee, "CPU job submission"});
    } else if (inner.callee == nullptr || !inner.callee->is_async) {
        fail(task.pos, "E_TYPE",
             "`.spawn` needs a call of an async function; `" + compact(task.text) + "` is not async");
    }
    const Signature& sig = analysis_.signatures.at(inner.callee);
    if (!job && sig.result.kind != Kind::Void) {
        fail(task.pos, "E_TYPE",
             "a spawned task must return void, but `" + inner.callee->name + "` returns " +
                 type_text(sig.result) + "; await it directly instead");
    }
    // 명시했거나 기본값으로 채운 슬롯에 같은 태스크 전달 규칙을 적용한다.
    const auto check_argument = [&](std::size_t param, Position at) {
        const Type& param_type = sig.params[param];
        const Kind leaf = leaf_type(param_type).kind;
        const bool allow_scoped_shared_borrow =
            !job &&
            ((param_type.is_borrowed_value() && param_type.borrow_kind() == BorrowKind::Shared &&
              !param_type.is_slice() && !param_type.referent().is_slice() && !param_type.is_cell_ref() &&
              is_sync_type(param_type.referent())) ||
             (param_type.is_str_ref() && !param_type.is_exclusive_borrow()));
        if (param_type.is_borrowed_value() && !allow_scoped_shared_borrow) {
            if (job && !is_sync_type(param_type))
                fail(at, "E_TYPE",
                     "a CPU job cannot share non-Sync type `" + type_text(param_type) + "` across threads");
            if (!job && param_type.borrow_kind() == BorrowKind::Shared &&
                !param_type.is_slice() && !param_type.referent().is_slice() &&
                (param_type.is_cell_ref() || !is_sync_type(param_type.referent()))) {
                fail(at, "E_BORROW",
                     "a child task cannot borrow non-Sync or interior-mutable type `" +
                         type_text(param_type.referent()) + "`");
            }
            fail(at, "E_BORROW", "a child task cannot capture a shared structure reference");
        }
        if (job && param_type.is_cell_ref())
            fail(at, "E_TYPE", "a CPU job cannot capture a shared Cell reference");
        if (job && inner.callee->params[param].type.name.find('&') != std::string::npos)
            fail(at, "E_TYPE", "a CPU job requires a value parameter; use str instead of &str");
        if (job && (leaf == Kind::Channel || leaf == Kind::Atomic))
            fail(at, "E_TYPE", "a CPU job cannot capture a shared " + type_text(param_type));
        if (job && !is_send_type(param_type))
            fail(at, "E_TYPE",
                 "cannot send non-Send type `" + type_text(param_type) + "` to a CPU job across threads");
        if (!allow_scoped_shared_borrow && is_owned(param_type) && !is_arc(param_type)) {
            fail(at, "E_MOVE",
                 "cannot pass move-only " + type_text(param_type) +
                     (job ? " to a CPU job in the reference executor" :
                            " to a spawned task; spawned tasks receive copies only"));
        }
        if (!job && !allow_scoped_shared_borrow && !is_send_type(param_type)) {
            const std::string ty = param_type.is_str_ref() ? "&str" : type_text(param_type);
            fail(at, "E_TYPE",
                 "cannot send non-Send type `" + ty + "` to a spawned task");
        }
    };
    for (std::size_t i = 0; i < task.args.size(); ++i) check_argument(inner.argument_slot(i), task.args[i].pos);
    for (const auto& argument : inner.default_arguments) check_argument(argument.first, task.pos);
    ExprInfo info;
    if (job && e.args.size() == 3) {
        const auto priority = simple_type(Kind::JobPriority);
        const Expr& arg = e.args[2];
        require_assignable(priority, check_expected(arg, scope, priority), arg.pos, "CPU job priority");
    }
    info.method = job ? Method::SpawnJob : Method::Spawn;
    info.type = void_type();
    return record(e, std::move(info));
}

struct Checker::SendSyncMemo {
    struct Key {
        const StructInfo* structure = nullptr;
        bool want_sync = false;
        bool operator==(const Key&) const = default;
    };
    struct KeyHash {
        std::size_t operator()(const Key& k) const noexcept {
            return std::hash<const StructInfo*>{}(k.structure) ^
                   (static_cast<std::size_t>(k.want_sync) * 0x9e3779b97f4a7c15ULL);
        }
    };
    // Send/Sync checking is purely conjunctive over reachable nodes, so any
    // (struct, want_sync) node already entered in this query does not need re-checking.
    std::unordered_set<Key, KeyHash> visited;
};

bool Checker::eval_send_sync(const Type& t, bool want_sync, SendSyncMemo& memo) {
    if (want_sync) {
        if (t.kind == Kind::Cell || t.kind == Kind::TaskScope ||
            t.kind == Kind::Closure || t.kind == Kind::RawPtr || t.kind == Kind::Slice ||
            is_live_handle(t.kind) || is_sync_guard(t)) {
            return false;
        }
        if (t.kind == Kind::Channel) {
            return eval_send_sync(channel_element(t), false, memo);
        }
        if (t.element) {
            return eval_send_sync(*t.element, true, memo);
        }
    } else {
        if (t.is_borrowed()) return false;
        if (t.kind == Kind::TaskScope || t.kind == Kind::Closure ||
            t.kind == Kind::RawPtr || is_sync_guard(t)) {
            return false;
        }
        if (t.kind == Kind::Cell) {
            return eval_send_sync(cell_element(t), false, memo);
        }
        if (t.kind == Kind::Channel) {
            return eval_send_sync(channel_element(t), false, memo);
        }
        if (t.element) {
            return eval_send_sync(*t.element, false, memo);
        }
    }
    if (t.kind == Kind::Struct && t.structure) {
        const SendSyncMemo::Key key{t.structure, want_sync};
        if (!memo.visited.insert(key).second) {
            return true;
        }

        if (t.structure->sync_kind() == SyncKind::Mutex) {
            return eval_send_sync(*t.structure->sync_payload(), false, memo);
        }
        if (t.structure->sync_kind() == SyncKind::RwLock) {
            return eval_send_sync(*t.structure->sync_payload(), false, memo) &&
                   (!want_sync || eval_send_sync(*t.structure->sync_payload(), true, memo));
        }
        if (t.structure->is_arc()) {
            if (!t.structure->fields.empty()) {
                const Type& payload = t.structure->fields.front();
                return eval_send_sync(payload, false, memo) &&
                       eval_send_sync(payload, true, memo);
            }
            return true;
        }
        if (const Type* vec_elem = t.structure->vector_element()) {
            return eval_send_sync(*vec_elem, want_sync, memo);
        }
        for (const auto& field : t.structure->fields) {
            if (!eval_send_sync(field, want_sync, memo)) return false;
        }
        for (const auto& variant : t.structure->variants) {
            for (const auto& field : variant.fields) {
                if (!eval_send_sync(field, want_sync, memo)) return false;
            }
        }
        return true;
    }
    return true;
}

bool Checker::is_sync_type(const Type& t) {
    SendSyncMemo memo;
    return eval_send_sync(t, true, memo);
}

bool Checker::is_send_type(const Type& t) {
    SendSyncMemo memo;
    return eval_send_sync(t, false, memo);
}

Type Checker::check_integer_unit_convert(const Expr& e, const Scope& scope, const Type& receiver) {
    const bool round = e.text == "round_convert";
    const std::string path = "." + e.text;
    require_arity(e, path, round ? 1 : 0, e.args.size() - 1);
    if (!e.method_type_argument) {
        fail(e.pos, "E_TYPE",
             "generic method `" + path + "` requires an explicit target unit type argument, e.g. `." +
                 e.text + "::<i32[s]>" + (round ? "(RoundingMode::HalfEven)`" : "()`"));
    }
    if (!e.extra_method_type_arguments.empty()) {
        fail(e.extra_method_type_arguments.front().pos, "E_TYPE",
             "method `" + path + "` takes a single target type argument");
    }
    if (!receiver.quantity) {
        fail(e.args.front().pos, "E_UNIT",
             "method `" + path + "` requires an integer quantity with a unit (i32[unit] or i64[unit])");
    }
    const Type target = resolve_type(*e.method_type_argument);
    const std::string_view expected_shape = receiver.kind == Kind::Int64 ? "i64[unit]" : "i32[unit]";
    if (target.kind == Kind::Int32 || target.kind == Kind::Int64) {
        if (!target.quantity) {
            fail(e.method_type_argument->pos, "E_UNIT",
                 "target of `" + path + "` must have a unit (" + std::string(expected_shape) + ")");
        }
        if (target.kind != receiver.kind) {
            fail(e.method_type_argument->pos, "E_TYPE",
                 "cannot use `" + path + "` between " + type_text(receiver) + " and " + type_text(target) +
                     "; receiver and target integer widths must match");
        }
    } else {
        fail(e.method_type_argument->pos, "E_TYPE",
             "target of `" + path + "` must be " + std::string(expected_shape) + ", got " + type_text(target));
    }
    if (round) {
        const Expr& mode_expr = e.args[1];
        const Type mode_type = check_expected(mode_expr, scope, simple_type(Kind::RoundingMode));
        require_signature_type(simple_type(Kind::RoundingMode), mode_type, mode_expr.pos,
                               "rounding mode argument of `.round_convert()`");
    }
    const IntegerUnitRatio ratio = receiver.kind == Kind::Int64
        ? i64_unit_ratio(receiver.unit, target.unit, e.pos)
        : i32_unit_ratio(receiver.unit, target.unit, e.pos);
    ExprInfo info;
    info.type = struct_type(option_type(target, e.pos));
    info.method = round ? Method::RoundConvert : Method::CheckedConvert;
    info.unit_ratio_num = ratio.num;
    info.unit_ratio_den = ratio.den;
    info.unit_ratio_overflow = ratio.overflow;
    return record(e, std::move(info));
}

} // namespace salus::engine_detail
