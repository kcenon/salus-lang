#include "analysis.hpp"
#include "engine_internal.hpp"
#include "mir.hpp"
#include "mir_verify.hpp"

#include <algorithm>
#include <map>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace salus::mir {
namespace {

bool uses_borrowed_struct_mir(const detail::Type& ref_ty) {
    return ref_ty.kind == detail::Kind::Ref && !ref_ty.is_str_ref() && !ref_ty.is_cell_ref() &&
           ref_ty.element &&
           (ref_ty.element->kind == detail::Kind::Struct ||
            ref_ty.element->kind == detail::Kind::Closure ||
            ref_ty.element->kind == detail::Kind::PatientId ||
            ref_ty.element->kind == detail::Kind::Secret) &&
           !(ref_ty.is_mut() && ref_ty.element->structure &&
             (ref_ty.element->structure->is_arc() || ref_ty.element->structure->is_box()));
}

[[noreturn]] void unsupported(Position pos, const std::string& what) {
    throw Diagnostic{pos, "E_MIR", "the MIR backend does not yet support " + what};
}

// 값의 정적 표시 접미사: 수량이면 그 단위, 아니면 빈 값이다.
std::string unit_suffix(const detail::Type& raw) {
    const detail::Type& type = raw.referent();
    const auto& unit = type.kind == detail::Kind::RangeValue ? type.structure->bounded_range()->base.unit : type.unit;
    if (!unit.symbols.empty()) return unit_text(unit);
    return {};
}

// 두 엔진은 배열이 함수에 전달되거나 그 자체가 원소인 경우를 포함해
// 같은 원소 타입과 논리적 길이를 받는다. 단위는 공통 검사기가 해석하며,
// 실행 시간에는 명시적 변환이나 표시에서만 필요하다.
class Types {
public:
    using FunctionIds = std::unordered_map<const salus::Function*, Index>;
    Types(Module& module, FunctionIds& ids, std::vector<const salus::Function*>& declarations)
        : module_(module), ids_(ids), declarations_(declarations) {}

    bool owns(Type type) const { return module_.owns(type); }

    Index extern_id(const std::string& name) const {
        for (Index i = 0; i < module_.externs.size(); ++i)
            if (module_.externs[i].name == name) return i;
        return none;
    }

    Type ref_slot_type(Type elem, bool is_mut) {
        const auto [it, added] = refs_.try_emplace({elem, is_mut}, module_.refs.size());
        if (added) module_.refs.push_back(RefShape{elem, is_mut});
        return {Type::Ref, it->second};
    }

    Type ref_element(Type ref_t) const { return module_.refs.at(ref_t.shape).element; }

    Type lower(const detail::Type& type, Position pos) {
        ++depth_;
        struct Decrement {
            int& d;
            ~Decrement() { --d; }
        } dec{depth_};
        Type out = lower_node(type, pos);
        if (depth_ == 1 && !pending_.empty()) drain_pending();
        return out;
    }

private:
    struct PendingStruct {
        Index id;
        const detail::StructInfo* info;
        bool is_closure;
        Position pos;
    };

    void drain_pending() {
        for (std::size_t idx = 0; idx < pending_.size(); ++idx) {
            const PendingStruct item = pending_[idx];
            const auto& info = *item.info;
            StructShape layout;
            layout.is_tuple = info.is_tuple();
            layout.is_closure = item.is_closure;
            if (!info.is_tuple() && info.decl) layout.name = info.decl->name;
            layout.is_arc = info.is_arc();
            layout.is_box = info.is_box();
            layout.repr_c = info.repr_c;
            switch (info.sync_kind()) {
            case detail::SyncKind::None: layout.sync_kind = StructShape::SyncKind::None; break;
            case detail::SyncKind::Mutex: layout.sync_kind = StructShape::SyncKind::Mutex; break;
            case detail::SyncKind::MutexGuard:
                layout.sync_kind = StructShape::SyncKind::MutexGuard;
                break;
            case detail::SyncKind::RwLock: layout.sync_kind = StructShape::SyncKind::RwLock; break;
            case detail::SyncKind::RwLockReadGuard:
                layout.sync_kind = StructShape::SyncKind::RwLockReadGuard;
                break;
            case detail::SyncKind::RwLockWriteGuard:
                layout.sync_kind = StructShape::SyncKind::RwLockWriteGuard;
                break;
            }
            if (const detail::Type* sp = info.sync_payload()) layout.sync_payload = lower(*sp, item.pos);
            if (const detail::Type* vec_elem = info.vector_element()) {
                layout.vector_element = lower(*vec_elem, item.pos);
                layout.vector_element_unit = unit_suffix(*vec_elem);
                layout.vector_element_protected = detail::is_protected_type(*vec_elem);
            }
            for (Index i = 0; i < info.fields.size(); ++i) {
                const Position fpos =
                    (info.decl && i < info.decl->fields.size()) ? info.decl->fields[i].pos : item.pos;
                layout.fields.push_back(lower(info.fields[i], fpos));
                layout.field_names.push_back(
                    (info.decl && i < info.decl->fields.size() && !info.decl->fields[i].name.empty())
                        ? info.decl->fields[i].name
                        : ("_" + std::to_string(i)));
                layout.field_units.push_back(unit_suffix(info.fields[i]));
                layout.field_protected.push_back(detail::is_protected_type(info.fields[i]));
            }
            for (const detail::VariantInfo& v : info.variants) {
                layout.variant_names.push_back(v.decl ? v.decl->name.name : std::string{});
                layout.variant_is_struct.push_back(v.decl && v.decl->form == VariantForm::Record);
                std::vector<Type> fields{Type::I32};
                std::vector<std::string> vnames{"_tag"};
                std::vector<std::string> vunits{""};
                std::vector<bool> vprot{false};
                for (Index i = 0; i < v.fields.size(); ++i) {
                    const Position fpos = (v.decl && i < v.decl->fields.size()) ? v.decl->fields[i].pos : item.pos;
                    fields.push_back(lower(v.fields[i], fpos));
                    vnames.push_back(
                        (v.decl && i < v.decl->fields.size() && !v.decl->fields[i].name.empty())
                            ? v.decl->fields[i].name
                            : ("_" + std::to_string(i)));
                    vunits.push_back(unit_suffix(v.fields[i]));
                    vprot.push_back(detail::is_protected_type(v.fields[i]));
                }
                layout.variants.push_back(std::move(fields));
                layout.variant_field_names.push_back(std::move(vnames));
                layout.variant_field_units.push_back(std::move(vunits));
                layout.variant_field_protected.push_back(std::move(vprot));
            }
            if (const auto* destructor = info.effective_destructor()) {
                const auto [id, added] = ids_.try_emplace(destructor, declarations_.size());
                layout.destructor = id->second;
                if (added) declarations_.push_back(destructor);
            }
            module_.structures[item.id] = std::move(layout);
        }
        pending_.clear();
    }

    Type lower_node(const detail::Type& type, Position pos) {
        using detail::Kind;
        switch (type.kind) {
        case Kind::Void:
        case Kind::Never: return Type::Unit;
        case Kind::Int32: case Kind::JobPriority: case Kind::RoundingMode: return Type::I32;
        case Kind::Cell: {
            detail::Type i32_type;
            i32_type.kind = Kind::Int32;
            return lower(type.element ? *type.element : i32_type, pos);
        }
        case Kind::Ref: {
            if (type.is_cell_ref()) return Type::CellRef;
            if (type.is_str_ref()) return Type::Text;
            if (uses_borrowed_struct_mir(type)) return lower(*type.element, pos);
            const Type elem = type.element ? lower(*type.element, pos) : Type::Unit;
            return ref_slot_type(elem, type.is_mut());
        }
        case Kind::FnPtr: {
            std::vector<Type> params;
            std::vector<bool> borrowed;
            Type result = Type::Unit;
            bool res_borrowed = false;
            if (type.fn_sig) {
                params.reserve(type.fn_sig->params.size());
                borrowed.reserve(type.fn_sig->params.size());
                for (const detail::Type& p : type.fn_sig->params) {
                    params.push_back(lower(p, pos));
                    borrowed.push_back(uses_borrowed_struct_mir(p));
                }
                result = lower(type.fn_sig->result, pos);
                res_borrowed = uses_borrowed_struct_mir(type.fn_sig->result);
            }
            const FnPtrKey key{params, borrowed, result, res_borrowed};
            const auto [it, added] = fn_ptrs_.try_emplace(key, module_.fn_ptrs.size());
            if (added) {
                module_.fn_ptrs.push_back(FnPtrShape{std::move(params), std::move(borrowed), result, res_borrowed});
            }
            return {Type::FnPtr, it->second};
        }
        case Kind::Int8: return Type::I8;
        case Kind::Int16: return Type::I16;
        case Kind::UInt8: return Type::U8;
        case Kind::UInt16: return Type::U16;
        case Kind::UInt32: return Type::U32;
        case Kind::UInt64: return Type::U64;
        case Kind::USize: return Type::USize;
        case Kind::RawPtr: return Type::RawPtr;
        case Kind::Slice: {
            const detail::Type& elem = *type.element;
            const Type mir_elem = lower(elem, pos);
            const std::string elem_unit = unit_suffix(elem);
            const bool elem_protected = detail::is_protected_type(elem);
            const bool mut_slice = type.is_mutable_slice();
            const auto [it, added] =
                slices_.try_emplace({mir_elem, elem_unit, elem_protected, mut_slice}, module_.slices.size());
            if (added) {
                module_.slices.push_back(SliceShape{mir_elem, elem_unit, elem_protected, mut_slice});
            }
            return {Type::Slice, it->second};
        }
        case Kind::Int64: return Type::I64;
        case Kind::Char: return Type::Char;
        case Kind::Range: return Type::Range;
        case Kind::RangeValue: {
            auto underlying = type;
            underlying.kind = detail::scalar_storage_kind(type);
            return lower(underlying, pos);
        }
        case Kind::Bytes:
        case Kind::TcpListener:
        case Kind::TcpStream:
        case Kind::Terminal:
        case Kind::StrMap: {
            const auto [it, added] = resources_.try_emplace(type.kind, module_.structures.size());
            if (added) {
                StructShape shape;
                shape.opaque_resource = true;
                module_.structures.push_back(std::move(shape));
            }
            return {Type::Struct, it->second};
        }
        case Kind::Secret: {
            const auto [it, added] = resources_.try_emplace(type.kind, module_.structures.size());
            if (added) {
                StructShape shape;
                shape.name = "Secret";
                shape.opaque_resource = true;
                shape.is_secret = true;
                module_.structures.push_back(std::move(shape));
            }
            return {Type::Struct, it->second};
        }
        case Kind::Bool: return Type::Bool;
        case Kind::Text: case Kind::LoincCode: case Kind::SnomedCode:
        case Kind::Kcd8Code: case Kind::Kcd9Code: return Type::Text;
        case Kind::Phi: return type.element ? lower(*type.element, pos) : Type::Phi;
        case Kind::PatientId: return Type::PatientId;
        case Kind::Number: return Type::F64;
        case Kind::Float32: return Type::F32;
        case Kind::Channel: module_.tasks = true; return Type::Channel;
        case Kind::TaskScope: return Type::TaskScope;
        case Kind::Atomic: module_.tasks = true; return Type::Atomic;
        // 공간 값은 단순한 Copy 스칼라이며, 프레임은 MIR 타입의 일부다.
        case Kind::Point: {
            if (!type.frame.marker)
                return type.frame == detail::Frame::Lps ? Type::PointLps : Type::PointRas;
            const auto& marker = type.frame.marker;
            PointKey key;
            if (marker->local) key.second = marker;
            else key.first = marker->qualified_name;
            const auto [space, added] = point_spaces_.try_emplace(key, module_.point_spaces.size());
            if (added) module_.point_spaces.push_back(detail::type_spelling(type));
            return {Type::PointSpace, space->second};
        }
        case Kind::Affine:
            // 공통 검사기는 프레임에서 자기 자신으로 가는 변환을 거부한다.
            if (type.frame == type.target) unsupported(pos, "this affine transform type");
            return type.frame == detail::Frame::Lps ? Type::AffineLpsRas : Type::AffineRasLps;
        case Kind::Array: {
            const Type element = lower(*type.element, pos);
            const std::string elem_unit = unit_suffix(*type.element);
            const bool elem_protected = detail::is_protected_type(*type.element);
            const auto [it, added] =
                shapes_.try_emplace({element, type.length, elem_unit, elem_protected}, module_.arrays.size());
            if (added) {
                ArrayShape shape{element, type.length, elem_unit, elem_protected};
                module_.arrays.push_back(std::move(shape));
            }
            return {Type::Array, it->second};
        }
        case Kind::Closure: case Kind::Struct: {
            const auto& info = *type.structure;
            const auto [id, added] = [&]() -> std::pair<Index, bool> {
                if (detail::is_option(type)) {
                    const detail::Type& pay = detail::option_payload(info);
                    const FieldKey key{lower(pay, pos), unit_suffix(pay), detail::is_protected_type(pay)};
                    const auto [it, fresh] = options_.try_emplace(key, module_.structures.size());
                    return {it->second, fresh};
                }
                if (detail::is_checked_result(type)) {
                    const detail::Type& ok_type = detail::result_success_type(info);
                    const detail::Type& err_type = detail::result_error_type(info);
                    const ResultKey shape{
                        FieldKey{lower(ok_type, pos), unit_suffix(ok_type), detail::is_protected_type(ok_type)},
                        FieldKey{lower(err_type, pos), unit_suffix(err_type), detail::is_protected_type(err_type)}};
                    const auto [it, fresh] = results_.try_emplace(shape, module_.structures.size());
                    return {it->second, fresh};
                }
                if (info.is_tuple()) {
                    std::vector<FieldKey> fields;
                    fields.reserve(info.fields.size());
                    for (const auto& field : info.fields)
                        fields.emplace_back(lower(field, pos), unit_suffix(field), detail::is_protected_type(field));
                    const auto [it, fresh] = tuples_.try_emplace(std::move(fields), module_.structures.size());
                    return {it->second, fresh};
                }
                const auto [it, fresh] = structs_.try_emplace(&info, module_.structures.size());
                return {it->second, fresh};
            }();
            if (added) {
                module_.structures.emplace_back();
                pending_.push_back(PendingStruct{
                    id, &info, type.kind == Kind::Closure || info.owned_future() != nullptr, pos});
            }
            return {Type::Struct, id};
        }
        default: unsupported(pos, "this value type");
        }
    }

    using PointKey = std::pair<std::string, std::shared_ptr<const detail::CoordinateMarker>>;
    using ShapeKey = std::tuple<Type, std::int32_t, std::string, bool>;
    using SliceKey = std::tuple<Type, std::string, bool, bool>;
    using RefKey = std::pair<Type, bool>;
    using FnPtrKey = std::tuple<std::vector<Type>, std::vector<bool>, Type, bool>;
    using FieldKey = std::tuple<Type, std::string, bool>;
    using ResultKey = std::pair<FieldKey, FieldKey>;
    Module& module_;
    FunctionIds& ids_;
    std::vector<const salus::Function*>& declarations_;
    std::map<detail::Kind, Index> resources_;
    std::map<ShapeKey, Index> shapes_;
    std::map<SliceKey, Index> slices_;
    std::map<RefKey, Index> refs_;
    std::map<FnPtrKey, Index> fn_ptrs_;
    std::unordered_map<const detail::StructInfo*, Index> structs_;
    std::map<ResultKey, Index> results_;
    std::map<FieldKey, Index> options_;
    std::map<std::vector<FieldKey>, Index> tuples_;
    std::map<PointKey, Index> point_spaces_;
    int depth_ = 0;
    std::vector<PendingStruct> pending_;
};

using Scope = detail::Bindings<Index>;
using FunctionIds = Types::FunctionIds;

// 리로드 뒤에도 이미 내린 명명 인자의 슬롯과 반환에서 제외한 대여 출처를 보존해야 한다.
// 같은 판에 고정된 호출은 피호출자의 서명과 몸체도 함께 남으므로 대상 이름에 조건을 걸지 않는다.
void remember_call_requirements(Function& caller, const Expr& expression, const detail::ExprInfo& checked) {
    if (checked.closure || checked.callee->local ||
        (checked.argument_slots.empty() && checked.excluded_text_sources.empty())) return;
    const auto target = std::pair{checked.callee->pos.file, checked.callee->name};
    if (!checked.argument_slots.empty()) {
        auto& names = caller.call_requirements.named[target];
        for (Index i = 0; i < expression.argument_labels.size(); ++i) {
            const auto& label = expression.argument_labels[i].name;
            if (!label.empty()) names.emplace(checked.argument_slot(i), label);
        }
    }
    if (!checked.excluded_text_sources.empty()) {
        auto& excluded = caller.call_requirements.excluded_text[target];
        excluded.insert(checked.excluded_text_sources.begin(), checked.excluded_text_sources.end());
    }
}

// 지역 함수와 클로저의 코드는 호출자의 판에 고정되지만, 그 안에서 부르는 모듈 함수는 새 판으로
// 바뀔 수 있다. 활성 프레임이 그 지역 코드를 나중에 실행하더라도 필요한 호출 조건을 미리 보존한다.
void inherit_local_requirements(Module& module) {
    // 암시적 drop은 Op::Call로 보이지 않는다. 소유 슬롯의 구조체·열거형·배열을 따라가며
    // 실제 정리 때 부를 수 있는 소멸자를 술어의 호출 그래프에 더한다.
    const auto add_destructors = [&](const Function& function, std::vector<Index>& pending_calls,
                                     FunctionNames& required) {
        std::vector<Type> pending;
        for (const Index owner : function.owners) pending.push_back(function.slots[owner]);
        std::set<Type> seen;
        while (!pending.empty()) {
            const Type type = pending.back();
            pending.pop_back();
            if (!seen.insert(type).second) continue;
            if (type.kind == Type::Array) {
                const auto& array = module.arrays[type.shape];
                if (array.length) pending.push_back(array.element);
            } else if (type.kind == Type::Struct) {
                const auto& shape = module.structures[type.shape];
                if (shape.destructor != none) {
                    const auto& destructor = module.functions[shape.destructor];
                    required.emplace(destructor.pos.file, destructor.name);
                    pending_calls.push_back(shape.destructor);
                }
                pending.insert(pending.end(), shape.fields.begin(), shape.fields.end());
                if (shape.vector_element) pending.push_back(*shape.vector_element);
                for (const auto& variant : shape.variants)
                    pending.insert(pending.end(), variant.begin(), variant.end());
            }
        }
    };
    // CPU 잡은 이미지 전체에 고정된다. 나머지 지역 호출의 순환은 함수 인덱스로 끊는다.
    const auto visit_local_code = [&](std::vector<Index> pending, auto visit) {
        if (pending.empty()) return;
        std::vector<bool> seen(module.functions.size());
        while (!pending.empty()) {
            const Index index = pending.back();
            pending.pop_back();
            if (seen[index]) continue;
            seen[index] = true;
            const auto& function = module.functions[index];
            visit(index, function);
            for (const auto& inst : function.code)
                if (inst.local_closure_call && inst.op != Op::SpawnJob) pending.push_back(inst.target);
        }
    };
    for (auto& function : module.functions) {
        std::vector<Index> pending;
        for (const auto& inst : function.code)
            if (inst.local_closure_call && inst.predicate_call) pending.push_back(inst.target);
        if (pending.empty()) continue;
        std::vector<bool> seen(module.functions.size());
        auto& required = function.call_requirements.pure_targets;
        // 이전 판의 모듈 함수가 이미 호출 스택에 있을 수 있다. 후보가 그 함수를 더 단순한
        // 순수 구현으로 바꿔도, 이전 본문에서 이어질 호출의 효과 제약을 지켜야 한다.
        while (!pending.empty()) {
            const Index index = pending.back();
            pending.pop_back();
            if (seen[index]) continue;
            seen[index] = true;
            const auto& restricted = module.functions[index];
            for (const auto& inst : restricted.code) {
                if (inst.op != Op::Call) continue;
                const auto& target = module.functions[inst.target];
                if (!inst.local_closure_call) required.emplace(target.pos.file, target.name);
                pending.push_back(inst.target);
            }
            add_destructors(restricted, pending, required);
        }
    }
    for (Index index = 0; index < module.functions.size(); ++index) {
        auto& function = module.functions[index];
        std::vector<Index> pinned_calls;
        for (const auto& inst : function.code)
            if (inst.local_closure_call && inst.op != Op::SpawnJob) pinned_calls.push_back(inst.target);
        auto& requirements = function.call_requirements;
        visit_local_code(std::move(pinned_calls), [&](Index target, const Function& local) {
            if (target != index) requirements.include(local.call_requirements);
        });
    }
}

class Lowerer {
public:
    Lowerer(const detail::Analysis& analysis, const FunctionIds& ids, Types& types, Function& fn,
            bool cancellable, bool debug, const Statement* repl_root = nullptr,
            std::vector<Index>* repl_binding_outputs = nullptr)
        : analysis_(analysis), ids_(ids), types_(types), fn_(fn), cancellable_(cancellable), debug_(debug),
          repl_root_(repl_root), repl_binding_outputs_(repl_binding_outputs) {}

    // 본문에서 아직 대상을 모르는 취소 분기를 모아 함수의 정리 경로에 연결한다. 소유 값과 반환 예정 값도 이 경로에서 정리한다.
    void body(const salus::Function& decl) {
        lower_body(decl);
        if (escape_.empty()) return;

        // 함수를 떠나는 취소: 정상 drop을 수행한 뒤 별도의 출구로 나간다.
        for (Index jump : escape_) fn_.code[jump].target = fn_.code.size();
        std::vector<Index> slots;
        for (auto it = fn_.owners.rbegin(); it != fn_.owners.rend(); ++it)
            if (*it != fn_.protected_result) slots.push_back(*it);
        if (fn_.protected_result != none) slots.push_back(fn_.protected_result);
        if (!slots.empty()) append(Op::Drop, decl.pos, none, std::move(slots));
        append(Op::CancelReturn, decl.pos);
    }

private:
    // -- 디버그 낮추기: 소스 지점과 그 지점이 관찰하는 바인딩 ----------
    // 디버그 낮추기가 없으면 이들 중 어느 것도 코드나 메타데이터를 생성하지 않는다.

    // 어휘 스코프가 끝나면 보이는 바인딩을 복원한다.
    class Visible {
    public:
        explicit Visible(Index& head) : head_(head), saved_(head) {}
        ~Visible() { head_ = saved_; }
        Visible(const Visible&) = delete;
        Visible& operator=(const Visible&) = delete;

    private:
        Index& head_;
        Index saved_;
    };

    // 도달 가능한 소스 문장이나 계약의 시작을 표시한다. 식이 명령어로 전혀
    // 낮춰지지 않는 경우에도 그렇다.
    void site(Position pos) {
        if (debug_ && live_) fn_.code[append(Op::Site, pos)].target = visible_;
    }

    // 바인딩을 그 어휘 스코프의 이후 지점에서 보이게 한다.
    void bind(const std::string& name, Index slot, const detail::Type& type) {
        if (!debug_) return;
        const bool masked = fn_.phi_map_body || detail::is_protected_type(type);
        fn_.bindings.push_back({name, slot, visible_, detail::type_spelling(type), unit_suffix(type), masked});
        visible_ = fn_.bindings.size() - 1;
    }

    void lower_body(const salus::Function& decl) {
        const detail::Signature& signature = analysis_.signatures.at(&decl);
        Scope params;
        for (Index i = 0; i < decl.params.size(); ++i) {
            params.locals.emplace(decl.params[i].name, i);
            bind(decl.params[i].name, i, signature.params.at(i));
        }
        for (const Contract& clause : decl.contracts)
            if (clause.kind == Contract::Kind::Post) has_post_ = true;
        const bool owned_result = types_.owns(fn_.result) && !signature.result.is_borrowed_value();
        if (has_post_ || owned_result) result_ = slot(fn_.result, signature.result.is_borrowed_value());
        if (owned_result) {
            fn_.protected_result = result_;
            active_.clear(); // 본문 정리와 사후조건을 거치는 동안 유지된다.
        }
        for (const Contract& clause : decl.contracts) {
            if (clause.kind == Contract::Kind::Pre) guard(clause, params, "pre");
        }
        Scope locals{&params, {}};
        const bool implicit_ok = detail::is_unit_result(signature.result) &&
            (decl.body.empty() || decl.body.back().kind != Statement::Kind::Tail ||
             analysis_.exprs.at(&decl.body.back().values.front()).type.kind == detail::Kind::Void);
        Index tail = statements(
            decl.body, locals, implicit_ok ? Type::Unit : fn_.result, decl.pos,
            !implicit_ok && signature.result.is_borrowed_value());
        if (live_) {
            const Position pos = decl.body.empty() ? decl.pos : decl.body.back().pos;
            if (implicit_ok) tail = make_variant(fn_.result, 0, {}, pos);
            exit(tail, pos);
        }
        if (!has_post_) return;

        // 모든 명시적 반환과 흘러내림은 같은 사후조건에 도달한다.
        for (Index jump : exits_) fn_.code[jump].target = fn_.code.size();
        live_ = true;
        for (const Contract& clause : decl.contracts) {
            if (clause.kind != Contract::Kind::Post) continue;
            const Visible restore(visible_);
            Scope post{&params, {}};
            if (!clause.binding.empty()) {
                post.locals.emplace(clause.binding, result_);
                bind(clause.binding, result_, signature.result);
            }
            guard(clause, post, "post");
        }
        finish_return(decl.pos, result_);
    }

    // 일시 중단될 수 있는 연산 뒤에는 현재 취소 처리기로 떠난다.
    // async 함수만 프레임 밖으로 전파한다.
    // 취소 여부를 확인하는 명령을 현재 핸들러 목록에 넣어 둔다. 정리 코드의 주소가 정해진 뒤 분기 대상을 채운다.
    void check(Position pos) {
        if (!cancellable_ || !live_) return;
        handler_->push_back(append(Op::JumpCancelled, pos));
    }

    Index task_scope(const Expr& e, Scope& scope) {
        const bool timed = e.kind == Expr::Kind::Timeout;
        Index deadline = none;
        if (timed) { // 둘러싼 스코프에서 한 번 평가된다.
            deadline = expression(e.args.front(), scope);
            if (!live_) return none;
        }
        const Index group = slot(Type::TaskScope);
        const Index owners = fn_.owners.size();
        append(timed ? Op::TimedOpen : Op::ScopeOpen, e.pos, group, operand(deadline));
        check(e.pos);
        const Index expired = timed ? append(Op::JumpExpired, e.pos, none, {group}) : none;

        std::vector<Index> inner;
        std::vector<Index>* outer = std::exchange(handler_, &inner);
        Scope local{&scope, {{e.text, group}}};
        const Visible restore(visible_);
        detail::Type binder;
        binder.kind = detail::Kind::TaskScope;
        bind(e.text, group, binder);
        expression(e.args.back(), local);
        if (live_) {
            append(Op::ScopeJoin, e.pos, none, {group});
            check(e.pos);
        }
        handler_ = outer;

        // 취소 정리는 스코프 안에서 할당된 모든 소유자를 다룬다.
        std::vector<Index> cleanup(fn_.owners.rbegin(), fn_.owners.rend() - owners);
        Index skip = none;
        if (!inner.empty()) {
            if (live_ && !cleanup.empty()) skip = append(Op::Jump, e.pos);
            for (Index jump : inner) fn_.code[jump].target = fn_.code.size();
            if (!cleanup.empty()) append(Op::Drop, e.pos, none, std::move(cleanup));
            live_ = true;
        }
        if (skip != none) fn_.code[skip].target = fn_.code.size();
        if (expired != none) {
            fn_.code[expired].target = fn_.code.size();
            live_ = true;
        }
        if (!live_) return none;
        const Index done = timed ? slot(Type::Bool) : none;
        append(Op::ScopeClose, e.pos, done, {group});
        check(e.pos);
        return done;
    }

    static std::vector<Index> operand(Index value) {
        return value == none ? std::vector<Index>{} : std::vector<Index>{value};
    }

    Index slot(Type t, bool borrowed = false) {
        if (t == Type::Unit) return none;
        const Index index = fn_.slots.size();
        fn_.slots.push_back(t);
        if (!borrowed && types_.owns(t)) {
            fn_.owners.push_back(index);
            active_.push_back(index);
        }
        return index;
    }

    Index place_ref_slot(Type t) {
        const Index index = slot(t, true);
        if (index != none && t.kind == Type::Array && !types_.owns(t)) {
            fn_.place_refs.push_back(index);
        }
        return index;
    }

    Index append(Op op, Position pos, Index dst = none, std::vector<Index> args = {}) {
        Instruction i{};
        i.op = op;
        i.pos = pos;
        i.dst = dst;
        i.args = std::move(args);
        fn_.code.push_back(std::move(i));
        if (debug_) fn_.debug_scopes.push_back(visible_);
        return fn_.code.size() - 1;
    }

    void copy(Index dst, Index src, Position pos) {
        if (dst != none) append(Op::Copy, pos, dst, {src});
    }

    void guard(const Contract& clause, Scope& scope, const char* kind) {
        site(clause.pos);
        const Index mark = active_.size();
        const Index condition = expression(clause.predicate, scope);
        close(mark, clause.pos);
        const Index at = append(Op::Guard, clause.pos, none, {condition});
        fn_.code[at].text = kind;
    }

    void drop_from(Index mark, Position pos) {
        if (active_.size() > mark) {
            std::vector<Index> slots(active_.rbegin(), active_.rend() - mark);
            append(Op::Drop, pos, none, std::move(slots));
        }
    }

    void close(Index mark, Position pos) {
        if (live_) drop_from(mark, pos);
        active_.resize(mark);
    }

    struct LoopTargets {
        Index mark, head;
        std::vector<Index> exits;
        Index result = none; // `loop`의 값 슬롯이다. 반복의 정리 영역보다 먼저 만들어 break 뒤에도 산다.
    };

    Index loop_jump(const Expr& e, Scope& scope) {
        if (e.kind == Expr::Kind::Break && !e.args.empty()) {
            // 값을 결과 슬롯으로 옮긴 뒤 반복의 임시값을 정리한다.
            const Index value = expression(e.args.front(), scope);
            if (!live_) return none;
            copy(loop_->result, value, e.pos);
        }
        drop_from(loop_->mark, e.pos);
        const Index at = append(Op::Jump, e.pos);
        if (e.kind == Expr::Kind::Break) loop_->exits.push_back(at);
        else fn_.code[at].target = loop_->head;
        live_ = false;
        return none;
    }

    // 같은 소스 위치와 바인딩 집합의 정지 지점이 바로 앞에 있으면 재사용한다. 반복할 때 중단점이 중복 발동하지 않게 한다.
    Index loop_site(Position pos) {
        const Index head = fn_.code.size();
        // 단독 문장에는 이미 이 바인딩을 가진 지점이 있다.
        if (debug_ && head && fn_.code.back().op == Op::Site && fn_.code.back().pos == pos &&
            fn_.code.back().target == visible_) return head - 1;
        site(pos);
        return head;
    }

    struct BoundedLoopSlots {
        Index counter;
        Index limit;
        Index one;
    };

    std::optional<BoundedLoopSlots> init_bounded_loop(const Expr& e) {
        if (!e.loop_bound) return std::nullopt;
        const Index counter = slot(Type::I64);
        const Index limit = slot(Type::I64);
        const Index one = slot(Type::I64);
        fn_.code[append(Op::Integer, e.pos, counter)].integer = 0;
        fn_.code[append(Op::Integer, e.pos, limit)].integer = *e.loop_bound;
        fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
        return BoundedLoopSlots{counter, limit, one};
    }

    void step_bounded_loop(const Expr& e, const std::optional<BoundedLoopSlots>& slots) {
        if (!slots) return;
        const Index ok = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, ok, {slots->counter, slots->limit})].text = "<";
        Instruction& guard = fn_.code[append(Op::Guard, e.pos, none, {ok})];
        guard.text = "bounded";
        guard.integer = *e.loop_bound;
        fn_.code[append(Op::Binary, e.pos, slots->counter, {slots->counter, slots->one})].text = "+";
    }

    Index while_loop(const Expr& e, Scope& scope) {
        const Index base = active_.size();
        const auto bound_slots = init_bounded_loop(e);
        const Index head = loop_site(e.pos);
        LoopTargets targets{base, head, {}};
        LoopTargets* outer = std::exchange(loop_, &targets);
        const bool patterned = e.kind == Expr::Kind::WhileLet;
        const auto slots = patterned ? binding_slots(e.arms.front().patterns.front()) : std::vector<Index>{};
        const Index temps = active_.size();
        const Expr& init = e.args.front();
        const Index value = expression(init, scope);
        std::vector<Index> misses;
        if (live_) {
            const Visible restore(visible_);
            Scope body{&scope, {}};
            if (patterned) {
                const auto& patterns = e.arms.front().patterns;
                const Index tag = pattern_tag(init, value);
                if (!analysis_.exprs.at(&init).pattern_exhaustive) match_patterns(value, tag, patterns, misses);
                project(patterns, slots, value, tag, false);
                publish_bindings(patterns.front(), slots, body);
            } else if (init.kind != Expr::Kind::Boolean || init.text != "true") {
                const Index at = append(Op::Branch, e.pos, none, {value});
                fn_.code[at].target = fn_.code.size();
                misses.push_back(at);
            }
            drop_from(temps, init.pos);
            step_bounded_loop(e, bound_slots);
            expression(e.args.back(), body);
            if (live_) {
                drop_from(base, e.pos);
                fn_.code[append(Op::Jump, e.pos)].target = head;
            }
        }
        const bool falls_through = !misses.empty();
        if (falls_through) {
            patch_misses(misses);
            drop_from(base, init.pos);
        }
        for (Index jump : targets.exits) fn_.code[jump].target = fn_.code.size();
        active_.resize(base);
        loop_ = outer;
        live_ = falls_through || !targets.exits.empty();
        return none;
    }

    // `loop`은 조건 분기가 없다. break 간선만 다음 명령으로 이어지며, 값 있는 break는 결과 슬롯을 채운다.
    Index loop_expression(const Expr& e, Scope& scope, Type type, bool borrowed_result = false) {
        const Index result = slot(type, borrowed_result);
        const Index base = active_.size();
        const auto bound_slots = init_bounded_loop(e);
        const Index head = loop_site(e.pos);
        LoopTargets targets{base, head, {}, result};
        LoopTargets* outer = std::exchange(loop_, &targets);
        {
            const Visible restore(visible_);
            Scope body{&scope, {}};
            step_bounded_loop(e, bound_slots);
            expression(e.args.front(), body);
            if (live_) {
                drop_from(base, e.pos);
                fn_.code[append(Op::Jump, e.pos)].target = head;
            }
        }
        for (Index jump : targets.exits) fn_.code[jump].target = fn_.code.size();
        active_.resize(base);
        loop_ = outer;
        live_ = !targets.exits.empty();
        return result;
    }

    Index for_await_loop(const Expr& e, Scope& scope) {
        loop_site(e.pos);
        const Expr& source = e.args.front();
        const auto& producer = analysis_.exprs.at(&source).type;
        if (producer.kind == detail::Kind::Never) return expression(source, scope);

        const Index base = active_.size();
        const Index snapshot = slot(types_.lower(producer, source.pos));
        const Index iteration = active_.size();
        const Index original = expression(source, scope);
        if (!live_) { active_.resize(base); return none; }
        copy(snapshot, original, source.pos);
        close(iteration, source.pos);

        const Position await = *e.for_await;
        const Index enter = debug_ ? append(Op::Jump, e.pos) : none;
        const Index head = loop_site(e.pos);
        if (enter != none) fn_.code[enter].target = fn_.code.size();
        const auto* method = analysis_.exprs.at(&e).callee;
        const auto& result = analysis_.signatures.at(method).result;
        const auto& element = detail::option_payload(*result.structure);
        const Index carrier = slot(types_.lower(result, await));
        fn_.code[append(Op::Call, await, carrier, {snapshot})].target = ids_.at(method);
        check(await);
        const Index tag = pattern_tag(result, carrier, await);
        const Index some = integer(Type::I32, 0, await);
        const Index test = compare_branch(tag, some, await, "==");
        fn_.code[test].target = fn_.code.size();

        LoopTargets targets{iteration, head, {}};
        LoopTargets* outer = std::exchange(loop_, &targets);
        {
            const Visible restore(visible_);
            Scope body{&scope, {}};
            const auto& patterns = e.arms.front().patterns;
            const auto slots = binding_slots(patterns.front());
            const Index temps = active_.size();
            const Index item = take_first_payload(carrier, types_.lower(element, await), await);
            project(patterns, slots, item, pattern_tag(element, item, await), false);
            close(temps, await);
            // None과 Some 양쪽에서 컨테이너를 정리한다. 항목은 이미 바인딩으로 이동했다.
            if (types_.owns(fn_.slots.at(carrier))) append(Op::Drop, await, none, {carrier});
            publish_bindings(patterns.front(), slots, body);
            expression(e.args.back(), body);
            if (live_) {
                drop_from(iteration, e.pos);
                fn_.code[append(Op::Jump, e.pos)].target = head;
            }
        }
        loop_ = outer;
        fn_.code[test].otherwise = fn_.code.size();
        live_ = true;
        drop_from(iteration, await);
        for (Index jump : targets.exits) fn_.code[jump].target = fn_.code.size();
        active_.resize(iteration);
        close(base, e.pos);
        return none;
    }

    Index for_loop(const Expr& e, Scope& scope) {
        if (e.for_await) return for_await_loop(e, scope);
        loop_site(e.pos);
        const Expr& iterable = e.args.front();
        const auto& sequence = analysis_.exprs.at(&iterable).type;
        if (sequence.kind == detail::Kind::Never) return expression(iterable, scope);
        const bool range = sequence.kind == detail::Kind::Range;
        const bool is_slice = sequence.kind == detail::Kind::Slice;
        const bool shared = sequence.is_borrowed_value();

        const Index base = active_.size();
        Index snapshot = shared ? none : slot(types_.lower(sequence, iterable.pos));
        const Index iteration = active_.size();
        const Index value = expression(iterable, scope);
        if (!live_) { active_.resize(base); return none; }
        if (shared) snapshot = value;
        else copy(snapshot, value, iterable.pos);
        close(iteration, iterable.pos); // 반복 가능 식보다 오래 사는 것은 스냅숏뿐이다.

        Index index = none, end = none, one = none;
        if (!range) {
            index = slot(Type::I32);
            end = slot(Type::I32);
            one = slot(Type::I32);
            fn_.code[append(Op::Integer, e.pos, index)].integer = 0;
            if (is_slice) append(Op::SliceLen, e.pos, end, {snapshot});
            else if (shared) append(Op::VecLen, e.pos, end, {snapshot});
            else fn_.code[append(Op::Integer, e.pos, end)].integer = sequence.length;
            fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
        }
        const auto bound_slots = init_bounded_loop(e);
        // 문장 지점은 반복 가능 식의 평가보다 앞선다. 역방향 간선에서는 반복 가능 식을
        // 평가하거나 두 번 멈추지 않고 그 소스 위치를 다시 방문한다.
        const Index enter = debug_ ? append(Op::Jump, e.pos) : none;
        const Index head = fn_.code.size();
        site(e.pos);
        if (enter != none) fn_.code[enter].target = fn_.code.size();
        const Index more = slot(Type::Bool);
        if (range) append(Op::RangeHasNext, e.pos, more, {snapshot});
        else fn_.code[append(Op::Binary, e.pos, more, {index, end})].text = "<";
        const Index test = append(Op::Branch, e.pos, none, {more});
        fn_.code[test].target = fn_.code.size();

        LoopTargets targets{iteration, head, {}};
        LoopTargets* outer = std::exchange(loop_, &targets);
        {
            const Visible restore(visible_);
            Scope body{&scope, {}};
            step_bounded_loop(e, bound_slots);
            const auto& patterns = e.arms.front().patterns;
            const detail::Type& seq_val = sequence.referent();
            const detail::Type* element =
                is_slice ? seq_val.element.get()
                         : (shared ? seq_val.structure->vector_element() : seq_val.element.get());
            const Type element_type = range ? Type(Type::I32) : types_.lower(*element, e.pos);
            // 소유 반복에서는 바인딩 슬롯이 임시 원소보다 오래 살아야 한다.
            const bool borrowed_elements = shared || is_slice;
            const auto owned_slots = borrowed_elements ? std::vector<Index>{} : binding_slots(patterns.front());
            const Index temps = active_.size();
            const Index item = slot(element_type, borrowed_elements);
            if (range) {
                append(Op::RangeTake, e.pos, item, {snapshot});
            } else {
                const Op get = is_slice ? Op::SliceIndex
                                        : (shared ? Op::VecElement
                                                  : (types_.owns(element_type) ? Op::TakeElement : Op::IndexArray));
                append(get, e.pos, item, {snapshot, index});
                fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
            }
            const auto slots = borrowed_elements ? binding_slots(patterns.front(), true, item) : owned_slots;
            const Index tag = range ? item : pattern_tag(*element, item, e.pos);
            project(patterns, slots, item, tag, borrowed_elements);
            close(temps, e.pos);
            publish_bindings(patterns.front(), slots, body);
            expression(e.args.back(), body);
            if (live_) {
                drop_from(iteration, e.pos);
                fn_.code[append(Op::Jump, e.pos)].target = head;
            }
        }
        loop_ = outer;
        fn_.code[test].otherwise = fn_.code.size();
        for (Index jump : targets.exits) fn_.code[jump].target = fn_.code.size();
        active_.resize(iteration);
        live_ = true;
        close(base, e.pos); // break나 소진 시 방문하지 않은 이동 전용 원소를 drop한다.
        return none;
    }

    const detail::Type& effective_receiver_type(const Expr& call_expr) const {
        const auto& meta = analysis_.exprs.at(&call_expr);
        const Expr& recv_e = call_expr.args.front();
        const detail::Type* cur = &analysis_.exprs.at(&recv_e).type.referent();
        if (recv_e.kind == Expr::Kind::Unary && recv_e.text == "*" && !recv_e.args.empty()) {
            const detail::Type& star_inner = analysis_.exprs.at(&recv_e.args.front()).type;
            if (!star_inner.is_ref() && engine_detail::is_box(star_inner)) {
                cur = &engine_detail::box_payload(star_inner).referent();
            }
        }
        for (std::size_t d = 0; d < meta.box_deref_depth; ++d) {
            cur = &engine_detail::box_payload(cur->referent()).referent();
        }
        return *cur;
    }

    Index lower_method_receiver(const Expr& call_expr, Scope& scope, bool borrow) {
        const auto& meta = analysis_.exprs.at(&call_expr);
        const Expr& arg_e = call_expr.args.front();
        const bool arg_is_box_deref = arg_e.kind == Expr::Kind::Unary && arg_e.text == "*" && !arg_e.args.empty() &&
            !analysis_.exprs.at(&arg_e.args.front()).type.is_ref() &&
            engine_detail::is_box(analysis_.exprs.at(&arg_e.args.front()).type);
        if (arg_is_box_deref && !borrow && meta.box_deref_depth == 0) {
            return expression(arg_e, scope, false);
        }
        const bool unwrap_deref = borrow && arg_e.kind == Expr::Kind::Unary && arg_e.text == "*" &&
            !arg_e.args.empty() &&
            (analysis_.exprs.at(&arg_e.args.front()).type.referent().kind == detail::Kind::Struct ||
             (call_expr.kind == Expr::Kind::Index &&
              analysis_.exprs.at(&arg_e.args.front()).type.referent().kind == detail::Kind::Array));
        Index value = (arg_is_box_deref || unwrap_deref)
            ? expression(arg_e.args.front(), scope, true)
            : expression(arg_e, scope, borrow || meta.box_deref_depth > 0);
        if (!live_) return none;
        detail::Type cur_dt = analysis_.exprs.at(&arg_e).type;
        if (arg_is_box_deref) {
            const detail::Type unwrapped = engine_detail::box_payload(analysis_.exprs.at(&arg_e.args.front()).type);
            const Index inner_val = slot(types_.lower(unwrapped, arg_e.pos), true);
            fn_.code[append(Op::Field, arg_e.pos, inner_val, {value})].target = 0;
            value = inner_val;
            cur_dt = unwrapped;
        }
        for (std::size_t d = 0; d < meta.box_deref_depth; ++d) {
            const detail::Type next_dt = engine_detail::box_payload(cur_dt.referent());
            const Index next_val = slot(types_.lower(next_dt, arg_e.pos), true);
            fn_.code[append(Op::Field, arg_e.pos, next_val, {value})].target = 0;
            value = next_val;
            cur_dt = next_dt;
        }
        return value;
    }

    Index vector_retain(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index vector = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const auto& predicate = info.closure->body;
        const Type element = types_.lower(analysis_.signatures.at(&predicate).params.front(), e.pos);
        const Index index = slot(Type::I32);
        const Index one = slot(Type::I32);
        const Index end = slot(Type::I32);
        fn_.code[append(Op::Integer, e.pos, index)].integer = 0;
        fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
        append(Op::VecLen, e.pos, end, {vector});

        const Index head = fn_.code.size();
        const Index more = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, more, {index, end})].text = "<";
        const Index test = append(Op::Branch, e.pos, none, {more});
        fn_.code[test].target = fn_.code.size();
        const Type raw_elem = element.kind == Type::Ref ? types_.ref_element(element) : element;
        const Index raw_item = slot(raw_elem, true);
        append(Op::VecElement, e.pos, raw_item, {vector, index});
        Index item = raw_item;
        if (element.kind == Type::Ref) {
            item = slot(element, true);
            append(Op::RefAddress, e.pos, item, {raw_item});
        }
        const Index kept = slot(Type::Bool);
        auto& call = fn_.code[append(Op::Call, e.pos, kept, {item})];
        call.target = ids_.at(&predicate);
        call.local_closure_call = true;
        call.predicate_call = info.predicate_call;

        const Index choose = append(Op::Branch, e.pos, none, {kept});
        fn_.code[choose].target = fn_.code.size();
        append(Op::VecRetainKeep, e.pos, none, {vector, index});
        const Index advance = append(Op::Jump, e.pos);
        fn_.code[choose].otherwise = fn_.code.size();
        const Index mark = active_.size();
        const Index removed = types_.owns(raw_elem) ? slot(raw_elem) : none;
        append(Op::VecRetainReject, e.pos, removed, {vector, index});
        close(mark, e.pos);

        fn_.code[advance].target = fn_.code.size();
        fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
        fn_.code[append(Op::Jump, e.pos)].target = head;
        fn_.code[test].otherwise = fn_.code.size();
        append(Op::VecRetainFinish, e.pos, none, {vector});
        return none;
    }

    Index phi_map(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index receiver = lower_method_receiver(e, scope, false);
        if (!live_) return none;
        Index unwrapped = receiver;
        if (fn_.slots.at(receiver) == Type::Phi) {
            unwrapped = slot(Type::Text);
            append(Op::Reveal, e.pos, unwrapped, {receiver});
        }
        const auto& mapper = *info.closure;
        std::vector<Index> args;
        args.reserve(mapper.captures.size() + 1);
        for (const auto& capture : mapper.captures) {
            args.push_back(*scope.find(capture.name));
        }
        args.push_back(unwrapped);
        const Type result_type = types_.lower(info.type, e.pos);
        const bool wrap_text_phi = result_type == Type::Phi;
        const Type call_type = wrap_text_phi ? Type::Text : result_type;
        const Index mapped = slot(call_type);
        auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
        call.target = ids_.at(&mapper.body);
        call.local_closure_call = true;
        if (wrap_text_phi) {
            const Index out = slot(Type::Phi);
            append(Op::Protect, e.pos, out, {mapped});
            return out;
        }
        return mapped;
    }

    Index option_map(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index receiver = lower_method_receiver(e, scope, false);
        if (!live_) return none;
        const Type result_type = types_.lower(info.type, e.pos);
        const Index result = slot(result_type);
        const detail::Type& recv_t = effective_receiver_type(e);
        const Index tag = pattern_tag(recv_t, receiver, e.pos);
        const Index some = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(tag, some, e.pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index some_mark = active_.size();
        const Type in_type = types_.lower(
            recv_t.structure->variants.front().fields.front(), e.pos);
        const Index payload = slot(in_type);
        auto& ext = fn_.code[append(types_.owns(in_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
        ext.target = 1;
        ext.integer = 0;
        const auto& mapper = *info.closure;
        std::vector<Index> args;
        args.reserve(mapper.captures.size() + 1);
        for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
        args.push_back(payload);
        const Type out_inner = types_.lower(analysis_.signatures.at(&mapper.body).result, e.pos);
        const Index mapped = slot(out_inner);
        auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
        call.target = ids_.at(&mapper.body);
        call.local_closure_call = true;
        const Index wrapped = make_variant(result_type, 0, {mapped}, e.pos);
        copy(result, wrapped, e.pos);
        close(some_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);

        fn_.code[test].otherwise = fn_.code.size();
        const Index none_mark = active_.size();
        const Index none_val = make_variant(result_type, 1, {}, e.pos);
        copy(result, none_val, e.pos);
        close(none_mark, e.pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    Index result_map(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index receiver = lower_method_receiver(e, scope, false);
        if (!live_) return none;
        const Type result_type = types_.lower(info.type, e.pos);
        const Index result = slot(result_type);
        const detail::Type& recv_t = effective_receiver_type(e);
        const Index tag = pattern_tag(recv_t, receiver, e.pos);
        const Index ok = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(tag, ok, e.pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index ok_mark = active_.size();
        const auto& src_struct = *recv_t.structure;
        const Type in_type = types_.lower(src_struct.variants.front().fields.front(), e.pos);
        const Index payload = slot(in_type);
        auto& ext = fn_.code[append(types_.owns(in_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
        ext.target = 1;
        ext.integer = 0;
        const auto& mapper = *info.closure;
        std::vector<Index> args;
        args.reserve(mapper.captures.size() + 1);
        for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
        args.push_back(payload);
        const Type out_inner = types_.lower(analysis_.signatures.at(&mapper.body).result, e.pos);
        const Index mapped = slot(out_inner);
        auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
        call.target = ids_.at(&mapper.body);
        call.local_closure_call = true;
        const Index wrapped = make_variant(result_type, 0, {mapped}, e.pos);
        copy(result, wrapped, e.pos);
        close(ok_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);

        fn_.code[test].otherwise = fn_.code.size();
        const Index err_mark = active_.size();
        const Type err_type = types_.lower(src_struct.variants.at(1).fields.front(), e.pos);
        const Index err_val = slot(err_type);
        auto& err_ext = fn_.code[append(types_.owns(err_type) ? Op::TakeField : Op::Field, e.pos, err_val, {receiver})];
        err_ext.target = 1;
        err_ext.integer = 1;
        const Index wrapped_err = make_variant(result_type, 1, {err_val}, e.pos);
        copy(result, wrapped_err, e.pos);
        close(err_mark, e.pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    Index result_map_or(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const detail::Type& recv_t = effective_receiver_type(e);
        const auto& src_struct = *recv_t.structure;
        const Type in_type = types_.lower(src_struct.variants.front().fields.front(), e.pos);
        const bool borrow_receiver = !types_.owns(in_type);
        const Index receiver = lower_method_receiver(e, scope, borrow_receiver);
        if (!live_) return none;
        const Index fallback = expression(e.args[1], scope);
        if (!live_) return none;
        const Type result_type = types_.lower(info.type, e.pos);
        const Index result = slot(result_type);
        const Index tag = pattern_tag(recv_t, receiver, e.pos);
        const Index ok = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(tag, ok, e.pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index ok_mark = active_.size();
        const Index payload = slot(in_type);
        auto& ext = fn_.code[append(types_.owns(in_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
        ext.target = 1;
        ext.integer = 0;
        const auto& mapper = *info.closure;
        std::vector<Index> args;
        args.reserve(mapper.captures.size() + 1);
        for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
        args.push_back(payload);
        const Index mapped = slot(result_type);
        auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
        call.target = ids_.at(&mapper.body);
        call.local_closure_call = true;
        call.predicate_call = info.predicate_call;
        copy(result, mapped, e.pos);
        close(ok_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);

        fn_.code[test].otherwise = fn_.code.size();
        copy(result, fallback, e.pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    Index vector_map(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index vector = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Type out_vec_type = types_.lower(info.type, e.pos);
        const Index out_vec = slot(out_vec_type);
        append(Op::MakeStruct, e.pos, out_vec, {});
        const auto& mapper = *info.closure;
        const Type in_elem = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
        const Type out_elem = types_.lower(analysis_.signatures.at(&mapper.body).result, e.pos);
        const Index index = slot(Type::I32);
        const Index one = slot(Type::I32);
        const Index end = slot(Type::I32);
        fn_.code[append(Op::Integer, e.pos, index)].integer = 0;
        fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
        append(Op::VecLen, e.pos, end, {vector});

        const Index head = fn_.code.size();
        const Index more = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, more, {index, end})].text = "<";
        const Index test = append(Op::Branch, e.pos, none, {more});
        fn_.code[test].target = fn_.code.size();
        const Index iter_mark = active_.size();
        const Index item = slot(in_elem, true);
        append(Op::VecElement, e.pos, item, {vector, index});
        std::vector<Index> args;
        args.reserve(mapper.captures.size() + 1);
        for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
        args.push_back(item);
        const Index mapped = slot(out_elem);
        auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
        call.target = ids_.at(&mapper.body);
        call.local_closure_call = true;
        append(Op::VecPush, e.pos, none, {out_vec, mapped});
        close(iter_mark, e.pos);

        fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
        fn_.code[append(Op::Jump, e.pos)].target = head;
        fn_.code[test].otherwise = fn_.code.size();
        return out_vec;
    }

    static bool is_owned_detail(const detail::Type& type) {
        const detail::Type* cur = &type;
        while (cur->kind == detail::Kind::Array && cur->element) cur = cur->element.get();
        if (cur->kind == detail::Kind::Ref) {
            return !cur->is_cell_ref() && !cur->is_str_ref() && cur->element && is_owned_detail(*cur->element);
        }
        return cur->owned_text || cur->kind == detail::Kind::Phi || cur->kind == detail::Kind::Secret ||
               cur->kind == detail::Kind::PatientId ||
               cur->kind == detail::Kind::Struct || cur->kind == detail::Kind::Cell ||
               cur->kind == detail::Kind::Closure || cur->kind == detail::Kind::Bytes ||
               cur->kind == detail::Kind::TcpListener || cur->kind == detail::Kind::TcpStream ||
               cur->kind == detail::Kind::Terminal || cur->kind == detail::Kind::StrMap;
    }

    Index emit_clone_value(Index src_slot, const detail::Type& raw_type, Position pos) {
        const auto clone_scalar_or_read = [&](Type dst_type) {
            const Index out = slot(dst_type);
            if (fn_.slots.at(src_slot).kind == Type::Ref) append(Op::RefRead, pos, out, {src_slot});
            else copy(out, src_slot, pos);
            return out;
        };
        const detail::Type& type = raw_type.referent();
        if (type.kind == detail::Kind::Phi) {
            if (!type.element) return clone_scalar_or_read(Type::Phi);
            return emit_clone_value(src_slot, *type.element, pos);
        }
        if (type.kind == detail::Kind::PatientId || !is_owned_detail(type) ||
            (type.kind == detail::Kind::Text && type.owned_text)) {
            return clone_scalar_or_read(types_.lower(type, pos));
        }
        if (type.kind == detail::Kind::Struct && type.structure && type.structure->is_arc()) {
            const Index out = slot(types_.lower(type, pos));
            append(Op::ArcClone, pos, out, {src_slot});
            return out;
        }
        if (type.kind == detail::Kind::Struct && type.structure && type.structure->is_box()) {
            const Type box_type = types_.lower(type, pos);
            const detail::Type& elem_type = type.structure->fields.front();
            const Index elem_slot = slot(types_.lower(elem_type, pos), true);
            fn_.code[append(Op::Field, pos, elem_slot, {src_slot})].target = 0;
            const Index cloned_elem = emit_clone_value(elem_slot, elem_type, pos);
            const Index out_box = slot(box_type);
            append(Op::MakeStruct, pos, out_box, {cloned_elem});
            return out_box;
        }
        if (type.kind == detail::Kind::Struct && type.structure && type.structure->is_tuple()) {
            const Type tup_type = types_.lower(type, pos);
            std::vector<Index> cloned_fields;
            cloned_fields.reserve(type.structure->fields.size());
            for (Index i = 0; i < type.structure->fields.size(); ++i) {
                const detail::Type& ftype = type.structure->fields[i];
                const Index fslot = slot(types_.lower(ftype, pos), true);
                fn_.code[append(Op::Field, pos, fslot, {src_slot})].target = i;
                cloned_fields.push_back(emit_clone_value(fslot, ftype, pos));
            }
            const Index out_tup = slot(tup_type);
            append(Op::MakeStruct, pos, out_tup, std::move(cloned_fields));
            return out_tup;
        }
        if (detail::is_checked_result(type)) {
            const Type res_type = types_.lower(type, pos);
            const Index result = slot(res_type);
            const Index tag = pattern_tag(type, src_slot, pos);
            const Index ok_tag = integer(Type::I32, 0, pos);
            const Index test = compare_branch(tag, ok_tag, pos, "==");

            fn_.code[test].target = fn_.code.size();
            const Index ok_mark = active_.size();
            if (type.structure->variants.front().fields.empty()) {
                copy(result, make_variant(res_type, 0, {}, pos), pos);
            } else {
                const detail::Type& ok_type = detail::result_success_type(*type.structure);
                const Index payload = slot(types_.lower(ok_type, pos), true);
                auto& ext = fn_.code[append(Op::Field, pos, payload, {src_slot})];
                ext.target = 1;
                ext.integer = 0;
                const Index cloned_ok = emit_clone_value(payload, ok_type, pos);
                copy(result, make_variant(res_type, 0, {cloned_ok}, pos), pos);
            }
            close(ok_mark, pos);
            const Index skip = append(Op::Jump, pos);

            fn_.code[test].otherwise = fn_.code.size();
            const Index err_mark = active_.size();
            if (type.structure->variants.at(1).fields.empty()) {
                copy(result, make_variant(res_type, 1, {}, pos), pos);
            } else {
                const detail::Type& err_type = detail::result_error_type(*type.structure);
                const Index payload = slot(types_.lower(err_type, pos), true);
                auto& ext = fn_.code[append(Op::Field, pos, payload, {src_slot})];
                ext.target = 1;
                ext.integer = 1;
                const Index cloned_err = emit_clone_value(payload, err_type, pos);
                copy(result, make_variant(res_type, 1, {cloned_err}, pos), pos);
            }
            close(err_mark, pos);
            fn_.code[skip].target = fn_.code.size();
            live_ = true;
            return result;
        }
        if (type.kind == detail::Kind::Array && type.element) {
            const Type arr_type = types_.lower(type, pos);
            const Type elem_mir = types_.lower(*type.element, pos);
            std::vector<Index> elems;
            elems.reserve(static_cast<std::size_t>(type.length));
            for (std::int32_t idx = 0; idx < type.length; ++idx) {
                const Index idx_slot = integer(Type::I32, idx, pos);
                const Index elem_slot = slot(elem_mir, true);
                append(Op::IndexArray, pos, elem_slot, {src_slot, idx_slot});
                elems.push_back(emit_clone_value(elem_slot, *type.element, pos));
            }
            const Index out_arr = slot(arr_type);
            append(Op::MakeArray, pos, out_arr, std::move(elems));
            return out_arr;
        }
        if (type.kind == detail::Kind::Struct && type.structure && type.structure->vector_element()) {
            const Type vec_type = types_.lower(type, pos);
            const Index out_vec = slot(vec_type);
            append(Op::MakeStruct, pos, out_vec, {});
            const auto& elem_type = *type.structure->vector_element();
            const Type elem_mir = types_.lower(elem_type, pos);
            const Index index = slot(Type::I32);
            const Index one = slot(Type::I32);
            const Index end = slot(Type::I32);
            fn_.code[append(Op::Integer, pos, index)].integer = 0;
            fn_.code[append(Op::Integer, pos, one)].integer = 1;
            append(Op::VecLen, pos, end, {src_slot});

            const Index head = fn_.code.size();
            const Index more = slot(Type::Bool);
            fn_.code[append(Op::Binary, pos, more, {index, end})].text = "<";
            const Index test = append(Op::Branch, pos, none, {more});
            fn_.code[test].target = fn_.code.size();
            const Index iter_mark = active_.size();
            const Index item = slot(elem_mir, true);
            append(Op::VecElement, pos, item, {src_slot, index});
            const Index cloned_item = emit_clone_value(item, elem_type, pos);
            append(Op::VecPush, pos, none, {out_vec, cloned_item});
            close(iter_mark, pos);

            fn_.code[append(Op::Binary, pos, index, {index, one})].text = "+";
            fn_.code[append(Op::Jump, pos)].target = head;
            fn_.code[test].otherwise = fn_.code.size();
            return out_vec;
        }
        if (detail::is_option(type)) {
            const Type opt_type = types_.lower(type, pos);
            const Index result = slot(opt_type);
            const Index tag = pattern_tag(type, src_slot, pos);
            const Index some = integer(Type::I32, 0, pos);
            const Index test = compare_branch(tag, some, pos, "==");

            fn_.code[test].target = fn_.code.size();
            const Index some_mark = active_.size();
            const detail::Type& payload_type = type.structure->variants.front().fields.front();
            const Index payload = slot(types_.lower(payload_type, pos), true);
            auto& ext = fn_.code[append(Op::Field, pos, payload, {src_slot})];
            ext.target = 1;
            ext.integer = 0;
            const Index cloned_payload = emit_clone_value(payload, payload_type, pos);
            const Index wrapped = make_variant(opt_type, 0, {cloned_payload}, pos);
            copy(result, wrapped, pos);
            close(some_mark, pos);
            const Index skip = append(Op::Jump, pos);

            fn_.code[test].otherwise = fn_.code.size();
            const Index none_mark = active_.size();
            const Index none_val = make_variant(opt_type, 1, {}, pos);
            copy(result, none_val, pos);
            close(none_mark, pos);

            fn_.code[skip].target = fn_.code.size();
            live_ = true;
            return result;
        }
        if (type.kind == detail::Kind::Struct && type.structure) {
            if (const auto it = analysis_.element_clone_methods.find(type.structure);
                it != analysis_.element_clone_methods.end()) {
                const Index out = slot(types_.lower(type, pos));
                auto& call = fn_.code[append(Op::Call, pos, out, {src_slot})];
                call.target = ids_.at(it->second);
                return out;
            }
        }
        unsupported(pos, "cloning this value");
    }

    Index cloned_receiver(const Expr& e, Scope& scope) {
        const Index receiver = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        return emit_clone_value(receiver, effective_receiver_type(e), e.pos);
    }

    Index vector_filter(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index vector = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Type out_vec_type = types_.lower(info.type, e.pos);
        const Index out_vec = slot(out_vec_type);
        append(Op::MakeStruct, e.pos, out_vec, {});
        const auto& predicate = *info.closure;
        const Type elem = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
        const Index index = slot(Type::I32);
        const Index one = slot(Type::I32);
        const Index end = slot(Type::I32);
        fn_.code[append(Op::Integer, e.pos, index)].integer = 0;
        fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
        append(Op::VecLen, e.pos, end, {vector});

        const Index head = fn_.code.size();
        const Index more = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, more, {index, end})].text = "<";
        const Index test = append(Op::Branch, e.pos, none, {more});
        fn_.code[test].target = fn_.code.size();
        const Index item = slot(elem, true);
        append(Op::VecElement, e.pos, item, {vector, index});
        std::vector<Index> args;
        args.reserve(predicate.captures.size() + 1);
        for (const auto& capture : predicate.captures) args.push_back(*scope.find(capture.name));
        args.push_back(item);
        const Index kept = slot(Type::Bool);
        auto& call = fn_.code[append(Op::Call, e.pos, kept, std::move(args))];
        call.target = ids_.at(&predicate.body);
        call.local_closure_call = true;
        const Index choose = append(Op::Branch, e.pos, none, {kept});
        fn_.code[choose].target = fn_.code.size();
        append(Op::VecPush, e.pos, none, {out_vec, item});
        const Index advance = append(Op::Jump, e.pos);
        fn_.code[choose].otherwise = fn_.code.size();
        fn_.code[advance].target = fn_.code.size();

        fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
        fn_.code[append(Op::Jump, e.pos)].target = head;
        fn_.code[test].otherwise = fn_.code.size();
        return out_vec;
    }

    Index variant_tag_check(const Expr& e, Scope& scope, bool expect_zero) {
        const Index receiver = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Index tag = pattern_tag(effective_receiver_type(e), receiver, e.pos);
        const Index zero = integer(Type::I32, 0, e.pos);
        const Index dst = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, dst, {tag, zero})].text = expect_zero ? "==" : "!=";
        return dst;
    }

    Index variant_unwrap_or(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index receiver = lower_method_receiver(e, scope, false);
        if (!live_) return none;
        const Index fallback = expression(e.args[1], scope);
        if (!live_) return none;
        const Type result_type = types_.lower(info.type, e.pos);
        const Index result = slot(result_type);
        const Index tag = pattern_tag(effective_receiver_type(e), receiver, e.pos);
        const Index zero = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(tag, zero, e.pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index ok_mark = active_.size();
        const Index payload = slot(result_type);
        auto& ext = fn_.code[append(types_.owns(result_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
        ext.target = 1;
        ext.integer = 0;
        copy(result, payload, e.pos);
        close(ok_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);

        fn_.code[test].otherwise = fn_.code.size();
        copy(result, fallback, e.pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    Index option_and_then(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index receiver = lower_method_receiver(e, scope, false);
        if (!live_) return none;
        const Type result_type = types_.lower(info.type, e.pos);
        const Index result = slot(result_type);
        const detail::Type& recv_t = effective_receiver_type(e);
        const Index tag = pattern_tag(recv_t, receiver, e.pos);
        const Index some = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(tag, some, e.pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index some_mark = active_.size();
        const Type in_type = types_.lower(
            recv_t.structure->variants.front().fields.front(), e.pos);
        const Index payload = slot(in_type);
        auto& ext = fn_.code[append(types_.owns(in_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
        ext.target = 1;
        ext.integer = 0;
        const auto& mapper = *info.closure;
        std::vector<Index> args;
        args.reserve(mapper.captures.size() + 1);
        for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
        args.push_back(payload);
        const Index mapped = slot(result_type);
        auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
        call.target = ids_.at(&mapper.body);
        call.local_closure_call = true;
        copy(result, mapped, e.pos);
        close(some_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);

        fn_.code[test].otherwise = fn_.code.size();
        const Index none_mark = active_.size();
        const Index none_val = make_variant(result_type, 1, {}, e.pos);
        copy(result, none_val, e.pos);
        close(none_mark, e.pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    Index result_and_then(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index receiver = lower_method_receiver(e, scope, false);
        if (!live_) return none;
        const Type result_type = types_.lower(info.type, e.pos);
        const Index result = slot(result_type);
        const detail::Type& recv_t = effective_receiver_type(e);
        const Index tag = pattern_tag(recv_t, receiver, e.pos);
        const Index ok = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(tag, ok, e.pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index ok_mark = active_.size();
        const auto& src_struct = *recv_t.structure;
        const Type in_type = types_.lower(src_struct.variants.front().fields.front(), e.pos);
        const Index payload = slot(in_type);
        auto& ext = fn_.code[append(types_.owns(in_type) ? Op::TakeField : Op::Field, e.pos, payload, {receiver})];
        ext.target = 1;
        ext.integer = 0;
        const auto& mapper = *info.closure;
        std::vector<Index> args;
        args.reserve(mapper.captures.size() + 1);
        for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
        args.push_back(payload);
        const Index mapped = slot(result_type);
        auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
        call.target = ids_.at(&mapper.body);
        call.local_closure_call = true;
        copy(result, mapped, e.pos);
        close(ok_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);

        fn_.code[test].otherwise = fn_.code.size();
        const Index err_mark = active_.size();
        const Type err_type = types_.lower(src_struct.variants.at(1).fields.front(), e.pos);
        const Index err_val = slot(err_type);
        auto& err_ext = fn_.code[append(types_.owns(err_type) ? Op::TakeField : Op::Field, e.pos, err_val, {receiver})];
        err_ext.target = 1;
        err_ext.integer = 1;
        const Index wrapped_err = make_variant(result_type, 1, {err_val}, e.pos);
        copy(result, wrapped_err, e.pos);
        close(err_mark, e.pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    Index result_map_err(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index receiver = lower_method_receiver(e, scope, false);
        if (!live_) return none;
        const Type result_type = types_.lower(info.type, e.pos);
        const Index result = slot(result_type);
        const detail::Type& recv_t = effective_receiver_type(e);
        const Index tag = pattern_tag(recv_t, receiver, e.pos);
        const Index ok = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(tag, ok, e.pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index ok_mark = active_.size();
        const auto& src_struct = *recv_t.structure;
        if (src_struct.variants.front().fields.empty()) {
            const Index wrapped_ok = make_variant(result_type, 0, {}, e.pos);
            copy(result, wrapped_ok, e.pos);
        } else {
            const Type ok_type = types_.lower(src_struct.variants.front().fields.front(), e.pos);
            const Index ok_val = slot(ok_type);
            auto& ok_ext = fn_.code[append(types_.owns(ok_type) ? Op::TakeField : Op::Field, e.pos, ok_val, {receiver})];
            ok_ext.target = 1;
            ok_ext.integer = 0;
            const Index wrapped_ok = make_variant(result_type, 0, {ok_val}, e.pos);
            copy(result, wrapped_ok, e.pos);
        }
        close(ok_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);

        fn_.code[test].otherwise = fn_.code.size();
        const Index err_mark = active_.size();
        const Type err_type = types_.lower(src_struct.variants.at(1).fields.front(), e.pos);
        const Index err_val = slot(err_type);
        auto& err_ext = fn_.code[append(types_.owns(err_type) ? Op::TakeField : Op::Field, e.pos, err_val, {receiver})];
        err_ext.target = 1;
        err_ext.integer = 1;
        const auto& mapper = *info.closure;
        std::vector<Index> args;
        args.reserve(mapper.captures.size() + 1);
        for (const auto& capture : mapper.captures) args.push_back(*scope.find(capture.name));
        args.push_back(err_val);
        const Type out_err = types_.lower(analysis_.signatures.at(&mapper.body).result, e.pos);
        const Index mapped = slot(out_err);
        auto& call = fn_.code[append(Op::Call, e.pos, mapped, std::move(args))];
        call.target = ids_.at(&mapper.body);
        call.local_closure_call = true;
        const Index wrapped_err = make_variant(result_type, 1, {mapped}, e.pos);
        copy(result, wrapped_err, e.pos);
        close(err_mark, e.pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    Index vector_is_empty(const Expr& e, Scope& scope) {
        const Index vector = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Index len = slot(Type::I32);
        append(Op::VecLen, e.pos, len, {vector});
        const Index zero = integer(Type::I32, 0, e.pos);
        const Index dst = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, dst, {len, zero})].text = "==";
        return dst;
    }

    Index vector_pop(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index vector = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Type result_type = types_.lower(info.type, e.pos);
        const Index result = slot(result_type);
        const Index len = slot(Type::I32);
        append(Op::VecLen, e.pos, len, {vector});
        const Index zero = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(len, zero, e.pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index empty_mark = active_.size();
        const Index none_val = make_variant(result_type, 1, {}, e.pos);
        copy(result, none_val, e.pos);
        close(empty_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);

        fn_.code[test].otherwise = fn_.code.size();
        const Index pop_mark = active_.size();
        const Index one = integer(Type::I32, 1, e.pos);
        const Index last = slot(Type::I32);
        fn_.code[append(Op::Binary, e.pos, last, {len, one})].text = "-";
        const Type elem_type = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
        const Index removed = slot(elem_type);
        append(Op::VecRemove, e.pos, removed, {vector, last});
        const Index some_val = make_variant(result_type, 0, {removed}, e.pos);
        copy(result, some_val, e.pos);
        close(pop_mark, e.pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    Index slice_len(const Expr& e, Scope& scope) {
        const Index slice = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Index dst = slot(Type::I32);
        append(Op::SliceLen, e.pos, dst, {slice});
        return dst;
    }

    Index slice_is_empty(const Expr& e, Scope& scope) {
        const Index slice = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Index len = slot(Type::I32);
        append(Op::SliceLen, e.pos, len, {slice});
        const Index zero = integer(Type::I32, 0, e.pos);
        const Index dst = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, dst, {len, zero})].text = "==";
        return dst;
    }

    Index slice_get(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index slice = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Index idx = expression(e.args.at(1), scope);
        if (!live_) return none;
        const Type result_type = types_.lower(info.type, e.pos);
        const Index result = slot(result_type);
        const Index len = slot(Type::I32);
        append(Op::SliceLen, e.pos, len, {slice});
        const Index zero = integer(Type::I32, 0, e.pos);
        const Index in_lo = compare_branch(idx, zero, e.pos, ">=");
        fn_.code[in_lo].target = fn_.code.size();
        const Index in_hi = compare_branch(idx, len, e.pos, "<");

        fn_.code[in_hi].target = fn_.code.size();
        const Index some_mark = active_.size();
        const Type elem_type = types_.lower(*effective_receiver_type(e).element, e.pos);
        const Index elem = slot(elem_type, true);
        append(Op::SliceIndex, e.pos, elem, {slice, idx});
        const Index some_val = make_variant(result_type, 0, {elem}, e.pos);
        copy(result, some_val, e.pos);
        close(some_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);

        const Index none_at = fn_.code.size();
        fn_.code[in_lo].otherwise = none_at;
        fn_.code[in_hi].otherwise = none_at;
        const Index empty_mark = active_.size();
        const Index none_val = make_variant(result_type, 1, {}, e.pos);
        copy(result, none_val, e.pos);
        close(empty_mark, e.pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    Index slice_first_or_last(const Expr& e, Scope& scope, const detail::ExprInfo& info, bool first) {
        const Index slice = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Type result_type = types_.lower(info.type, e.pos);
        const Index result = slot(result_type);
        const Index len = slot(Type::I32);
        append(Op::SliceLen, e.pos, len, {slice});
        const Index zero = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(len, zero, e.pos, "==");

        fn_.code[test].target = fn_.code.size();
        const Index empty_mark = active_.size();
        const Index none_val = make_variant(result_type, 1, {}, e.pos);
        copy(result, none_val, e.pos);
        close(empty_mark, e.pos);
        const Index skip = append(Op::Jump, e.pos);

        fn_.code[test].otherwise = fn_.code.size();
        const Index some_mark = active_.size();
        Index idx = zero;
        if (!first) {
            const Index one = integer(Type::I32, 1, e.pos);
            idx = slot(Type::I32);
            fn_.code[append(Op::Binary, e.pos, idx, {len, one})].text = "-";
        }
        const Type elem_type = types_.lower(*effective_receiver_type(e).element, e.pos);
        const Index elem = slot(elem_type, true);
        append(Op::SliceIndex, e.pos, elem, {slice, idx});
        const Index some_val = make_variant(result_type, 0, {elem}, e.pos);
        copy(result, some_val, e.pos);
        close(some_mark, e.pos);

        fn_.code[skip].target = fn_.code.size();
        live_ = true;
        return result;
    }

    Index lower_slice_borrow(const Expr& e, Scope& scope, const detail::ExprInfo& meta) {
        const Expr& operand = e.args.front();
        const bool has_range = operand.kind == Expr::Kind::Index && operand.args.size() == 2 &&
                               operand.args[1].kind == Expr::Kind::Range;
        const Expr& base = has_range ? operand.args[0] : operand;
        const bool is_mut = e.text == "&mut";
        const detail::Type& base_detail = analysis_.exprs.at(&base).type.referent();
        const Type base_mir = types_.lower(base_detail, base.pos);
        Index base_slot = none;
        if (base.kind == Expr::Kind::Name) {
            const Index local = *scope.find(base.text);
            if (is_mut && base_detail.kind == detail::Kind::Array && !types_.owns(base_mir) &&
                fn_.slots.at(local).kind == Type::Array) {
                append(Op::ArrayDetach, base.pos, local, {local});
            }
            base_slot = local;
        } else if (base.kind == Expr::Kind::Unary && base.text == "*") {
            const detail::Type& star_inner = analysis_.exprs.at(&base.args.front()).type;
            if (!star_inner.is_ref() && engine_detail::is_box(star_inner)) {
                const Index box_slot = expression(base.args.front(), scope, true);
                if (!live_) return none;
                const detail::Type unwrapped = engine_detail::box_payload(star_inner);
                base_slot = slot(types_.lower(unwrapped, base.pos), true);
                fn_.code[append(Op::Field, base.pos, base_slot, {box_slot})].target = 0;
            } else {
                base_slot = expression(base.args.front(), scope, true);
                if (!live_) return none;
            }
        } else if (base.kind == Expr::Kind::Field || base.kind == Expr::Kind::Index) {
            std::vector<const Expr*> steps;
            const Expr* root_expr = &base;
            while (root_expr->kind == Expr::Kind::Field || root_expr->kind == Expr::Kind::Index) {
                steps.push_back(root_expr);
                root_expr = &root_expr->args.front();
            }
            std::reverse(steps.begin(), steps.end());
            const Index root_slot = root_expr->kind == Expr::Kind::Unary && root_expr->text == "*"
                ? expression(root_expr->args.front(), scope, true)
                : *scope.find(root_expr->text);
            if (!live_) return none;
            std::vector<Index> containers(steps.size() + 1, none);
            std::vector<Index> indices(steps.size(), none);
            containers[0] = root_slot;
            for (std::size_t k = 0; k < steps.size(); ++k) {
                const Expr& step = *steps[k];
                const auto& step_info = analysis_.exprs.at(&step);
                const Type step_type = types_.lower(step_info.type, step.pos);
                const Index next_slot = place_ref_slot(step_type);
                if (step.kind == Expr::Kind::Field) {
                    fn_.code[append(Op::Field, step.pos, next_slot, {containers[k]})].target = step_info.field_index;
                } else {
                    indices[k] = expression(step.args[1], scope);
                    if (!live_) return none;
                    const auto& seq = analysis_.exprs.at(&step.args.front()).type.referent();
                    const Op get_op = seq.kind == detail::Kind::Slice ? Op::SliceIndex
                                    : (seq.kind == detail::Kind::Struct && seq.structure->is_vector()
                                           ? Op::VecIndex
                                           : Op::IndexArray);
                    append(get_op, step.pos, next_slot, {containers[k], indices[k]});
                }
                containers[k + 1] = next_slot;
            }
            if (is_mut && base_detail.kind == detail::Kind::Array && !types_.owns(base_mir)) {
                Index written = slot(base_mir);
                append(Op::ArrayDetach, base.pos, written, {containers.back()});
                for (std::size_t k = steps.size(); k-- > 0; ) {
                    const Expr& step = *steps[k];
                    if (step.kind == Expr::Kind::Field) {
                        const auto& step_info = analysis_.exprs.at(&step);
                        fn_.code[append(Op::StoreField, step.pos, none, {containers[k], written})].target =
                            step_info.field_index;
                        break;
                    }
                    const auto& seq = analysis_.exprs.at(&step.args.front()).type.referent();
                    if (seq.kind == detail::Kind::Slice) {
                        append(Op::SliceSet, step.pos, none, {containers[k], indices[k], written});
                        break;
                    }
                    if (seq.kind == detail::Kind::Struct && seq.structure->is_vector()) {
                        append(Op::VecSet, step.pos, none, {containers[k], indices[k], written});
                        break;
                    }
                    const Type arr_type = fn_.slots.at(containers[k]);
                    if (types_.owns(arr_type)) {
                        append(Op::ArraySet, step.pos, none, {containers[k], indices[k], written});
                        break;
                    }
                    const Index dst = (k == 0) ? root_slot : slot(arr_type);
                    append(Op::ArraySet, step.pos, dst, {containers[k], indices[k], written});
                    if (k == 0) break;
                    written = dst;
                }
                Index cur = root_slot;
                for (std::size_t k = 0; k < steps.size(); ++k) {
                    const Expr& step = *steps[k];
                    const auto& step_info = analysis_.exprs.at(&step);
                    const Type step_type = types_.lower(step_info.type, step.pos);
                    const Index next_slot = place_ref_slot(step_type);
                    if (step.kind == Expr::Kind::Field) {
                        fn_.code[append(Op::Field, step.pos, next_slot, {cur})].target = step_info.field_index;
                    } else {
                        const auto& seq = analysis_.exprs.at(&step.args.front()).type.referent();
                        const Op get_op = seq.kind == detail::Kind::Slice ? Op::SliceIndex
                                        : (seq.kind == detail::Kind::Struct && seq.structure->is_vector()
                                               ? Op::VecIndex
                                               : Op::IndexArray);
                        append(get_op, step.pos, next_slot, {cur, indices[k]});
                    }
                    cur = next_slot;
                }
                base_slot = cur;
            } else {
                base_slot = containers.back();
            }
        } else {
            base_slot = expression(base, scope, true);
            if (!live_) return none;
        }
        const auto emit_base_len = [&]() -> Index {
            if (base_detail.kind == detail::Kind::Array) {
                return integer(Type::I32, base_detail.length, e.pos);
            }
            const Index len = slot(Type::I32);
            const Op len_op = base_detail.kind == detail::Kind::Slice ? Op::SliceLen : Op::VecLen;
            append(len_op, e.pos, len, {base_slot});
            return len;
        };
        Index lo = none;
        Index hi = none;
        bool inclusive = false;
        if (has_range) {
            const Expr& range = operand.args[1];
            inclusive = is_inclusive_range(range.text);
            std::size_t arg_idx = 0;
            lo = range.range_open_start ? integer(Type::I32, 0, e.pos)
                                        : expression(range.args[arg_idx++], scope);
            if (!live_) return none;
            hi = range.range_open_end ? emit_base_len()
                                      : expression(range.args[arg_idx++], scope);
            if (!live_) return none;
        } else {
            lo = integer(Type::I32, 0, e.pos);
            hi = emit_base_len();
        }
        const Type slice_mir = types_.lower(meta.type, e.pos);
        const Index dst = slot(slice_mir, true);
        Instruction& inst = fn_.code[append(Op::MakeSlice, e.pos, dst, {base_slot, lo, hi})];
        // Bit 0: inclusive (`..=`), bit 1: mutable slice (metadata for MIR inspection).
        inst.integer = (inclusive ? 1 : 0) | (is_mut ? 2 : 0);
        return dst;
    }

    Index vector_clear(const Expr& e, Scope& scope) {
        const Index vector = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Type elem_type = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
        const Index zero = integer(Type::I32, 0, e.pos);
        const Index one = integer(Type::I32, 1, e.pos);
        const Index head = fn_.code.size();
        const Index len = slot(Type::I32);
        append(Op::VecLen, e.pos, len, {vector});
        const Index test = compare_branch(len, zero, e.pos, ">");
        fn_.code[test].target = fn_.code.size();
        const Index iter_mark = active_.size();
        const Index last = slot(Type::I32);
        fn_.code[append(Op::Binary, e.pos, last, {len, one})].text = "-";
        const Index removed = slot(elem_type);
        append(Op::VecRemove, e.pos, removed, {vector, last});
        close(iter_mark, e.pos);
        fn_.code[append(Op::Jump, e.pos)].target = head;
        fn_.code[test].otherwise = fn_.code.size();
        return none;
    }

    Index vector_fold(const Expr& e, Scope& scope, const detail::ExprInfo& info) {
        const Index vector = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Index init_val = expression(e.args[1], scope);
        if (!live_) return none;
        const Type acc_type = types_.lower(info.type, e.pos);
        const Index acc = slot(acc_type);
        copy(acc, init_val, e.pos);
        const auto& cb = *info.closure;
        const Type elem_type = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
        const Index index = slot(Type::I32);
        const Index one = slot(Type::I32);
        const Index end = slot(Type::I32);
        fn_.code[append(Op::Integer, e.pos, index)].integer = 0;
        fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
        append(Op::VecLen, e.pos, end, {vector});

        const Index head = fn_.code.size();
        const Index more = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, more, {index, end})].text = "<";
        const Index test = append(Op::Branch, e.pos, none, {more});
        fn_.code[test].target = fn_.code.size();
        const Index iter_mark = active_.size();
        const Index item = slot(elem_type, true);
        append(Op::VecElement, e.pos, item, {vector, index});
        std::vector<Index> args;
        args.reserve(cb.captures.size() + 2);
        for (const auto& capture : cb.captures) args.push_back(*scope.find(capture.name));
        args.push_back(acc);
        args.push_back(item);
        const Index next_acc = slot(acc_type);
        auto& call = fn_.code[append(Op::Call, e.pos, next_acc, std::move(args))];
        call.target = ids_.at(&cb.body);
        call.local_closure_call = true;
        copy(acc, next_acc, e.pos);
        close(iter_mark, e.pos);

        fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
        fn_.code[append(Op::Jump, e.pos)].target = head;
        fn_.code[test].otherwise = fn_.code.size();
        return acc;
    }

    Index vector_quantifier(const Expr& e, Scope& scope, const detail::ExprInfo& info, bool is_any) {
        const Index vector = lower_method_receiver(e, scope, true);
        if (!live_) return none;
        const Index res = slot(Type::Bool);
        fn_.code[append(Op::Boolean, e.pos, res)].integer = !is_any ? 1 : 0;
        const auto& predicate = *info.closure;
        const Type elem_type = types_.lower(*effective_receiver_type(e).structure->vector_element(), e.pos);
        const Index index = slot(Type::I32);
        const Index one = slot(Type::I32);
        const Index end = slot(Type::I32);
        fn_.code[append(Op::Integer, e.pos, index)].integer = 0;
        fn_.code[append(Op::Integer, e.pos, one)].integer = 1;
        append(Op::VecLen, e.pos, end, {vector});

        const Index head = fn_.code.size();
        const Index more = slot(Type::Bool);
        fn_.code[append(Op::Binary, e.pos, more, {index, end})].text = "<";
        const Index test = append(Op::Branch, e.pos, none, {more});
        fn_.code[test].target = fn_.code.size();
        const Index item = slot(elem_type, true);
        append(Op::VecElement, e.pos, item, {vector, index});
        std::vector<Index> args;
        args.reserve(predicate.captures.size() + 1);
        for (const auto& capture : predicate.captures) args.push_back(*scope.find(capture.name));
        args.push_back(item);
        const Index matched = slot(Type::Bool);
        auto& call = fn_.code[append(Op::Call, e.pos, matched, std::move(args))];
        call.target = ids_.at(&predicate.body);
        call.local_closure_call = true;
        const Index check_match = append(Op::Branch, e.pos, none, {matched});
        Index early_exit = none;
        if (is_any) {
            fn_.code[check_match].target = fn_.code.size();
            fn_.code[append(Op::Boolean, e.pos, res)].integer = 1;
            early_exit = append(Op::Jump, e.pos);
            fn_.code[check_match].otherwise = fn_.code.size();
        } else {
            fn_.code[check_match].otherwise = fn_.code.size();
            fn_.code[append(Op::Boolean, e.pos, res)].integer = 0;
            early_exit = append(Op::Jump, e.pos);
            fn_.code[check_match].target = fn_.code.size();
        }
        fn_.code[append(Op::Binary, e.pos, index, {index, one})].text = "+";
        fn_.code[append(Op::Jump, e.pos)].target = head;
        const Index done = fn_.code.size();
        fn_.code[test].otherwise = done;
        fn_.code[early_exit].target = done;
        return res;
    }

    void finish_return(Position pos, Index value) {
        std::vector<Index> params;
        for (Index i : fn_.owners) {
            if (i >= fn_.parameters) break;
            params.push_back(i);
        }
        if (!params.empty()) {
            std::reverse(params.begin(), params.end());
            append(Op::Drop, pos, none, std::move(params));
        }
        append(Op::Return, pos, none, operand(value));
    }

    void exit(Index value, Position pos) {
        if (result_ != none) {
            copy(result_, value, pos);
            value = result_;
        }
        drop_from(0, pos);
        if (has_post_) {
            exits_.push_back(append(Op::Jump, pos));
        } else {
            finish_return(pos, value);
        }
        live_ = false;
    }

    Index statements(
        const std::vector<Statement>& stmts, Scope& scope, Type type, Position pos,
        bool borrowed_result = false) {
        // 결과는 블록 정리 후에도 살아남는다. let 바인딩도 마찬가지로 소멸자가 패닉하더라도
        // 초기화 식이 만든 임시 값보다 오래 산다.
        const Index saved = (types_.owns(type) && !borrowed_result) ? slot(type) : none;
        const Index block = active_.size();
        const Visible restore(visible_);
        Index tail = none;
        for (const Statement& st : stmts) {
            if (st.kind != Statement::Kind::LocalStructure && st.kind != Statement::Kind::LocalFunction) site(st.pos);
            if (st.kind == Statement::Kind::LetElse) {
                pattern_let(st, scope);
                if (!live_) break;
                continue;
            }
            Index local = none;
            if (st.kind == Statement::Kind::Let && analysis_.locals.at(&st).kind == detail::Kind::Closure) {
                const auto* closure = analysis_.locals.at(&st).closure;
                if (closure->access != CaptureAccess::Consume && !analysis_.passed_callbacks.contains(closure)) {
                    auto& storage = closure_slots_[closure];
                    storage.clear();
                    for (const auto& capture : closure->captures) {
                        const Index source = *scope.find(capture.name);
                        const Index captured = slot(fn_.slots.at(source));
                        append(Op::Bind, st.pos, captured, {source});
                        storage.push_back(captured);
                    }
                    continue;
                }
            }
            const bool borrowed_let = st.kind == Statement::Kind::Let && analysis_.locals.at(&st).is_borrowed_value();
            if (st.kind == Statement::Kind::Let) {
                const Position init_pos = st.values.empty() ? st.pos : st.values.front().pos;
                const auto& local_type = analysis_.locals.at(&st);
                local = slot(types_.lower(local_type, init_pos), borrowed_let);
            }
            const Index temps = active_.size();
            const Index v = st.values.empty() ? none : expression(st.values.front(), scope);
            if (!live_) break;
            switch (st.kind) {
            case Statement::Kind::Let: {
                append(Op::Bind, st.pos, local, {v});
                scope.locals.emplace(st.name, local);
                if (&st == repl_root_) repl_binding_outputs_->push_back(local);
                bind(st.name, local, analysis_.locals.at(&st));
                break;
            }
            case Statement::Kind::Tail: tail = v; break;
            case Statement::Kind::Expression: break;
            case Statement::Kind::LocalStructure: break;
            case Statement::Kind::LocalFunction: break;
            case Statement::Kind::LetElse: break; // 위에서 자체 임시 스코프와 함께 이미 낮춰졌다.
            case Statement::Kind::Return:
                exit(v, st.pos);
                active_.resize(block);
                return none;
            }
            if (st.kind != Statement::Kind::Tail) close(temps, st.pos);
        }
        if (live_ && saved != none) copy(saved, tail, pos);
        close(block, pos);
        return saved == none ? tail : saved;
    }

    // 살아 있는 각 분기에서 나온 값을 공통 결과 슬롯에 복사한다. 반환 등으로 이미 빠져나간 분기에서는 값을 읽지 않는다.
    Index branch(const Expr& e, Scope& scope, Type type, bool borrowed_result = false) {
        const Index condition = expression(e.args[0], scope);
        if (!live_) return none;
        const Index at = append(Op::Branch, e.pos, none, {condition});
        const Index result = slot(type, borrowed_result);
        fn_.code[at].target = fn_.code.size();
        const Index yes = expression(e.args[1], scope);
        Index skip = none;
        if (live_) {
            copy(result, yes, e.pos);
            skip = append(Op::Jump, e.pos);
        }
        fn_.code[at].otherwise = fn_.code.size();
        live_ = true;
        const Index no = e.args.size() == 3 ? expression(e.args[2], scope) : none;
        if (live_) copy(result, no, e.pos);
        if (skip != none) {
            fn_.code[skip].target = fn_.code.size();
            live_ = true;
        }
        return result;
    }

    // 호출자가 비교의 성공 간선과 실패 간선을 패치한다.
    Index compare_branch(Index subject, Index literal, Position pos, const char* op) {
        const Index test = slot(Type::Bool);
        fn_.code[append(Op::Binary, pos, test, {subject, literal})].text = op;
        return append(Op::Branch, pos, none, {test});
    }

    Index pattern_branch(Index subject, const Pattern& p, std::int32_t bound, const char* op) {
        const bool boolean = p.kind == Pattern::Kind::Boolean;
        const Type subject_type = fn_.slots.at(subject);
        const Index literal = slot(boolean ? Type::Bool : subject_type);
        fn_.code[append(boolean ? Op::Boolean : Op::Integer, p.pos, literal)].integer = bound;
        return compare_branch(subject, literal, p.pos, op);
    }

    void patch_misses(std::vector<Index>& branches) {
        for (Index at : branches) fn_.code[at].otherwise = fn_.code.size();
        branches.clear();
    }

    bool nested_pattern(const Pattern& pattern) const {
        return std::ranges::any_of(pattern.fields, [&](const PatternField& field) {
            return analysis_.tests_pattern_value(field.pattern);
        });
    }

    Index borrowed_payload(Index subject, detail::PatternStep step, Position pos) {
        const Index dst = slot(types_.lower(step.type(), pos), true);
        auto& load = fn_.code[append(Op::Field, pos, dst, {subject})];
        load.target = step.slot();
        if (step.variant) load.integer = step.variant->tag;
        return dst;
    }

    Index test_scalar(Index subject, const Pattern& p, std::vector<Index>& misses) {
        if (p.kind == Pattern::Kind::String) {
            const Index literal = slot(Type::Text);
            fn_.code[append(Op::String, p.pos, literal)].text = p.literal;
            return compare_branch(subject, literal, p.pos, "==");
        }
        if (p.lo != p.hi) {
            const Index lower = pattern_branch(subject, p, p.lo, ">=");
            fn_.code[lower].target = fn_.code.size();
            misses.push_back(lower);
        }
        return pattern_branch(subject, p, p.hi, p.lo == p.hi ? "==" : "<=");
    }

    void test_variant(Index subject, Index tag, const Pattern& p, std::vector<Index>& misses) {
        const auto& info = analysis_.patterns.at(&p);
        const auto test = pattern_branch(tag, p, info.variant->tag, "==");
        fn_.code[test].target = fn_.code.size();
        misses.push_back(test);
        for (std::size_t i = 0; i < p.fields.size(); ++i) {
            const Pattern& child = p.fields[i].pattern;
            if (!analysis_.tests_pattern_value(child)) continue;
            const std::size_t field = info.fields[i];
            const Index value = borrowed_payload(subject, {info.variant, field}, child.pos);
            if (analysis_.pattern_variant(child)) {
                test_variant(value, pattern_tag(info.variant->fields[field], value, child.pos), child, misses);
            } else {
                const Index last = test_scalar(value, child, misses);
                fn_.code[last].target = fn_.code.size();
                misses.push_back(last);
            }
        }
    }

    // 성공한 대안은 공유되는 하나의 guard/본문으로 점프한다. 실패한
    // 비교는 다음 대안이나 다음 arm으로 흘러내린다.
    void match_patterns(Index value, Index subject, const std::vector<Pattern>& patterns, std::vector<Index>& misses) {
        std::vector<Index> hits;
        std::vector<Index> jumps;
        for (const Pattern& p : patterns) {
            patch_misses(misses);
            if (!analysis_.tests_pattern_value(p)) break;
            if (nested_pattern(p)) {
                test_variant(value, subject, p, misses);
                jumps.push_back(append(Op::Jump, p.pos));
                continue;
            }
            Index hit;
            if (const auto* variant = analysis_.pattern_variant(p)) {
                hit = pattern_branch(subject, p, variant->tag, "==");
            } else {
                hit = test_scalar(subject, p, misses);
            }
            hits.push_back(hit);
            misses.push_back(hit);
        }
        for (Index at : hits) fn_.code[at].target = fn_.code.size();
        for (Index at : jumps) fn_.code[at].target = fn_.code.size();
    }

    // 데이터를 담은 열거형은 활성 변형 태그를 먼저 읽는다. 정수·불리언 등은 원래 값을 바로 패턴과 비교한다.
    Index pattern_tag(const Expr& init, Index subject) {
        return pattern_tag(analysis_.exprs.at(&init).type, subject, init.pos);
    }

    Index pattern_tag(const detail::Type& raw_t, Index subject, Position pos) {
        const detail::Type& t = raw_t.referent();
        if (t.kind != detail::Kind::Struct || t.structure->variants.empty()) return subject;
        const Index tag = slot(Type::I32);
        fn_.code[append(Op::Field, pos, tag, {subject})].target = 0;
        return tag;
    }

    std::vector<Index> binding_slots(const Pattern& p, bool guard = false, Index subject = none) {
        std::vector<Index> slots;
        const auto entry = analysis_.patterns.find(&p);
        if (entry != analysis_.patterns.end()) for (const auto& b : entry->second.bindings) {
            slots.push_back(guard && b.path.empty() ? subject : slot(types_.lower(b.type, p.pos), guard));
        }
        return slots;
    }

    void publish_bindings(const Pattern& first, const std::vector<Index>& slots, Scope& scope) {
        for (Index i = 0; i < slots.size(); ++i) {
            const auto& b = analysis_.patterns.at(&first).bindings[i];
            scope.locals.emplace(b.name, slots[i]);
            bind(b.name, slots[i], b.type);
        }
    }

    void project(const std::vector<Pattern>& patterns, const std::vector<Index>& slots, Index subject, Index tag, bool guard) {
        if (slots.empty()) return;
        // 대안들은 같은 지역 변수를 공유하지만 서로 다른 오프셋을 투영할 수 있다.
        std::vector<Index> exits;
        for (const Pattern& p : patterns) {
            const auto& info = analysis_.patterns.at(&p);
            if (p.kind == Pattern::Kind::Binding) {
                if (slots.front() != subject) copy(slots.front(), subject, p.pos);
                break;
            }
            std::vector<Index> misses;
            if (info.variant && &p != &patterns.back()) test_variant(subject, tag, p, misses);
            for (Index i = 0; i < slots.size(); ++i) {
                const Index dst = slots[i];
                const Type dst_t = fn_.slots.at(dst);
                const bool move = !guard && types_.owns(dst_t);
                const auto& path = info.bindings[i].path;
                Index parent = subject;
                for (std::size_t depth = 0; depth + 1 < path.size(); ++depth)
                    parent = borrowed_payload(parent, path[depth], p.pos);
                const auto& leaf = path.back();
                if (dst_t.kind == Type::Ref && !info.bindings[i].type.is_mut()) {
                    const Type elem_t = types_.ref_element(dst_t);
                    const Index val_slot = slot(elem_t, true);
                    auto& load = fn_.code[append(Op::Field, p.pos, val_slot, {parent})];
                    load.target = leaf.slot();
                    if (leaf.variant) load.integer = leaf.variant->tag;
                    append(Op::RefAddress, p.pos, dst, {val_slot});
                } else {
                    auto& load = fn_.code[append(move ? Op::TakeField : Op::Field, p.pos, dst, {parent})];
                    load.target = leaf.slot();
                    if (leaf.variant) load.integer = leaf.variant->tag;
                }
            }
            if (!misses.empty()) {
                exits.push_back(append(Op::Jump, p.pos));
                patch_misses(misses);
            }
            if (!info.variant) break;
        }
        for (Index at : exits) fn_.code[at].target = fn_.code.size();
    }

    void pattern_let(const Statement& st, Scope& scope) {
        const auto slots = binding_slots(st.patterns.front());
        const Index temps = active_.size(); // 바인딩된 지역 변수는 초기화 식 정리 후에도 살아남는다.
        const Expr& init = st.values.front();
        const Index subject = expression(init, scope);
        if (!live_) return;
        const Index tag = pattern_tag(init, subject);
        std::vector<Index> misses;
        if (st.values.size() == 2) match_patterns(subject, tag, st.patterns, misses);
        project(st.patterns, slots, subject, tag, false);
        drop_from(temps, st.pos);
        if (!misses.empty()) {
            const Index success = append(Op::Jump, st.pos);
            patch_misses(misses);
            drop_from(temps, st.pos);
            active_.resize(temps);
            expression(st.values[1], scope); // 실패 경로는 발산하며 바깥 이름만 본다.
            fn_.code[success].target = fn_.code.size();
            live_ = true;
        }
        active_.resize(temps);
        publish_bindings(st.patterns.front(), slots, scope);
    }

    Index match(const Expr& e, Scope& scope, Type type, bool borrowed_result = false) {
        const bool conditional = e.kind == Expr::Kind::IfLet;
        const bool shared = analysis_.exprs.at(&e.args.front()).type.is_borrowed_value();
        Index result = conditional ? slot(type, borrowed_result) : none;
        const Index head = active_.size();
        const Index subject = expression(e.args.front(), scope);
        if (!live_) return none;
        if (e.arms.empty()) {
            append(Op::Unreachable, e.pos);
            live_ = false;
            return none;
        }
        const Index tag = pattern_tag(e.args.front(), subject);
        if (!conditional) result = slot(type, borrowed_result);
        std::vector<Index> exits, misses;
        for (const MatchArm& arm : e.arms) {
            patch_misses(misses);
            // 완전성 검사는 마지막 arm에 도달하면 일치함을 증명한다.
            const bool fallback = &arm == &e.arms.back();
            if (!fallback) match_patterns(subject, tag, arm.patterns, misses);
            else if (conditional) drop_from(head, e.pos);
            if (arm.guard) {
                const Visible restore(visible_);
                Scope local{&scope, {}};
                const auto slots = binding_slots(arm.patterns.front(), true, subject);
                project(arm.patterns, slots, subject, tag, true);
                publish_bindings(arm.patterns.front(), slots, local);
                const Expr& guard = e.args[*arm.guard];
                site(guard.pos);
                const Index value = expression(guard, local);
                if (live_) {
                    const Index at = append(Op::Branch, guard.pos, none, {value});
                    fn_.code[at].target = fn_.code.size();
                    misses.push_back(at);
                }
            }
            if (live_) {
                const Visible restore(visible_);
                Scope local{&scope, {}};
                const Index mark = active_.size();
                const auto slots = binding_slots(arm.patterns.front(), shared, subject);
                project(arm.patterns, slots, subject, tag, shared);
                publish_bindings(arm.patterns.front(), slots, local);
                const Expr& body = e.args[arm.value];
                if (!(e.implicit_else && fallback)) site(body.pos);
                const Index value = expression(body, local);
                if (live_) copy(result, value, body.pos);
                if (conditional || !slots.empty()) close(mark, body.pos);
                if (live_) {
                    if (conditional && !fallback) drop_from(head, body.pos);
                    exits.push_back(append(Op::Jump, body.pos));
                }
            }
            live_ = !misses.empty();
            if (!live_) break;
        }
        for (Index at : exits) fn_.code[at].target = fn_.code.size();
        live_ = !exits.empty();
        if (conditional) active_.resize(head);
        return result;
    }

    Index logical(const Expr& e, Scope& scope) {
        const Index left = expression(e.args[0], scope);
        if (!live_) return none;
        const Index result = slot(Type::Bool);
        copy(result, left, e.pos); // 왼쪽 값은 우회 경로에서의 결과이기도 하다.
        const Index at = append(Op::Branch, e.pos, none, {left});
        const Index rhs = fn_.code.size();
        // 오른쪽 임시 값은 둘러싼 문장에 속한다. 우회된
        // 소유 슬롯은 빈 채로 남고 일반 문장 정리는 이를 건너뛴다.
        const Index right = expression(e.args[1], scope);
        if (live_) copy(result, right, e.pos);
        const Index end = fn_.code.size();
        const bool conjunction = e.text == "&&";
        fn_.code[at].target = conjunction ? rhs : end;
        fn_.code[at].otherwise = conjunction ? end : rhs;
        live_ = true; // 반환하는 오른쪽 피연산자라도 우회 경로는 살아 있게 남긴다.
        return result;
    }

    // 표시되는 값의 정적 표시 접미사: 수량이면 그 단위, 아니면 빈 값이다.
    std::string display_unit(const Expr& shown_expr) const {
        return unit_suffix(analysis_.exprs.at(&shown_expr).type);
    }

    Index integer(Type type, std::int64_t value, Position pos) {
        const Index dst = slot(type);
        fn_.code[append(Op::Integer, pos, dst)].integer = value;
        return dst;
    }

    Index make_variant(Type type, std::int32_t tag, std::vector<Index> payload, Position pos) {
        payload.insert(payload.begin(), integer(Type::I32, tag, pos));
        const Index dst = slot(type);
        fn_.code[append(Op::MakeStruct, pos, dst, std::move(payload))].integer = tag;
        return dst;
    }

    Index float32(float value, Position pos) {
        const Index dst = slot(Type::F32);
        fn_.code[append(Op::Float, pos, dst)].number32 = value;
        return dst;
    }

    Index code_parse(const Expr& e, Scope& scope, Type type, std::int32_t system) {
        const Index text = expression(e.args.front(), scope);
        if (!live_) return none;
        const Index result = slot(type);
        const Index ok = slot(Type::Bool);
        fn_.code[append(Op::CodeValid, e.pos, ok, {text})].integer = system;
        const Index branch = append(Op::Branch, e.pos, none, {ok});
        fn_.code[branch].target = fn_.code.size();
        const Index mark = active_.size();
        copy(result, make_variant(type, 0, {text}, e.pos), e.pos);
        close(mark, e.pos);
        const Index end_ok = append(Op::Jump, e.pos);

        fn_.code[branch].otherwise = fn_.code.size();
        const Type parse_error = types_.lower(detail::parse_error_type(), e.pos);
        const Index invalid = make_variant(parse_error, 0, {}, e.pos);
        copy(result, make_variant(type, 1, {invalid}, e.pos), e.pos);
        close(mark, e.pos);
        fn_.code[end_ok].target = fn_.code.size();
        return result;
    }

    Index integer_unit_convert(const Expr& e, Scope& scope, Type type, const detail::ExprInfo& meta) {
        const Index value = expression(e.args.front(), scope);
        if (!live_) return none;
        const bool round = meta.method == detail::Method::RoundConvert;
        std::vector<Index> operands{value};
        if (round) {
            const Index mode = expression(e.args[1], scope);
            if (!live_) return none;
            operands.push_back(mode);
        }
        const Type target = fn_.slots.at(value);
        const Index result = slot(type);
        const Index ok = slot(Type::Bool);
        auto& ok_inst = fn_.code[append(Op::IntUnitConvertOk, e.pos, ok, operands)];
        ok_inst.unit_ratio_num = meta.unit_ratio_num;
        ok_inst.unit_ratio_den = meta.unit_ratio_den;
        ok_inst.integer = meta.unit_ratio_overflow;

        const Index branch = append(Op::Branch, e.pos, none, {ok});
        fn_.code[branch].target = fn_.code.size();
        const Index mark = active_.size();
        const Index converted = slot(target);
        auto& val_inst = fn_.code[append(Op::IntUnitConvertValue, e.pos, converted, std::move(operands))];
        val_inst.unit_ratio_num = meta.unit_ratio_num;
        val_inst.unit_ratio_den = meta.unit_ratio_den;
        val_inst.integer = meta.unit_ratio_overflow;
        copy(result, make_variant(type, 0, {converted}, e.pos), e.pos);
        close(mark, e.pos);
        const Index end_ok = append(Op::Jump, e.pos);

        fn_.code[branch].otherwise = fn_.code.size();
        copy(result, make_variant(type, 1, {}, e.pos), e.pos);
        close(mark, e.pos);
        fn_.code[end_ok].target = fn_.code.size();
        return result;
    }

    Index bounded_range_from_str(const Expr& e, Scope& scope, Type type, const detail::BoundedRange& range) {
        const Index text = expression(e.args.front(), scope);
        if (!live_) return none;
        std::int32_t scalar_kind = -1;
        switch (range.base.kind) {
        case detail::Kind::UInt8: scalar_kind = 0; break;
        case detail::Kind::UInt16: scalar_kind = 1; break;
        case detail::Kind::UInt32: scalar_kind = 2; break;
        case detail::Kind::Int32: scalar_kind = 3; break;
        case detail::Kind::Int64: scalar_kind = 4; break;
        case detail::Kind::Float32: scalar_kind = 5; break;
        case detail::Kind::Int8: scalar_kind = 6; break;
        case detail::Kind::Int16: scalar_kind = 7; break;
        default: unsupported(e.pos, "range deserialization");
        }
        const Index result = slot(type);
        const Index ok = slot(Type::Bool);
        fn_.code[append(Op::TextParseIntOk, e.pos, ok, {text})].integer = scalar_kind;
        const Index parsed_branch = append(Op::Branch, e.pos, none, {ok});
        fn_.code[parsed_branch].target = fn_.code.size();

        const Type base = types_.lower(range.base, e.pos);
        const Index raw = slot(base);
        fn_.code[append(Op::TextParseIntValue, e.pos, raw, {text})].integer = scalar_kind;
        Index minimum, maximum;
        bool inclusive = true;
        if (const auto* floating = std::get_if<detail::RangeBounds<float>>(&range.bounds)) {
            minimum = float32(floating->lower, e.pos);
            maximum = float32(floating->upper, e.pos);
            inclusive = floating->inclusive;
        } else {
            const auto& bounds = std::get<detail::RangeBounds<std::int64_t>>(range.bounds);
            minimum = integer(base, bounds.lower, e.pos);
            maximum = integer(base, bounds.upper, e.pos);
            inclusive = bounds.inclusive;
        }
        const Index low = compare_branch(raw, minimum, e.pos, ">=");
        fn_.code[low].target = fn_.code.size();
        const Index high = compare_branch(raw, maximum, e.pos, inclusive ? "<=" : "<");
        fn_.code[high].target = fn_.code.size();
        const Index mark = active_.size();
        copy(result, make_variant(type, 0, {raw}, e.pos), e.pos);
        close(mark, e.pos);
        const Index end_ok = append(Op::Jump, e.pos);

        fn_.code[low].otherwise = fn_.code[high].otherwise = fn_.code.size();
        const Type parse_error = types_.lower(detail::parse_error_type(), e.pos);
        const Index oob = make_variant(parse_error, 1, {}, e.pos);
        copy(result, make_variant(type, 1, {oob}, e.pos), e.pos);
        close(mark, e.pos);
        const Index end_oob = append(Op::Jump, e.pos);

        fn_.code[parsed_branch].otherwise = fn_.code.size();
        const Index invalid = make_variant(parse_error, 0, {}, e.pos);
        copy(result, make_variant(type, 1, {invalid}, e.pos), e.pos);
        close(mark, e.pos);
        fn_.code[end_ok].target = fn_.code[end_oob].target = fn_.code.size();
        return result;
    }

    Index checked_range(const Expr& e, Scope& scope, Type type, const detail::BoundedRange* range) {
        const Index input = expression(e.args.front(), scope);
        if (!live_) return none;
        const Index result = slot(type);
        Index minimum, maximum;
        bool inclusive = true;
        if (!range) {
            minimum = integer(Type::I32, 0, e.pos);
            maximum = integer(Type::I32, 255, e.pos);
        } else if (const auto* floating = std::get_if<detail::RangeBounds<float>>(&range->bounds)) {
            minimum = float32(floating->lower, e.pos);
            maximum = float32(floating->upper, e.pos);
            inclusive = floating->inclusive;
        } else {
            const auto& bounds = std::get<detail::RangeBounds<std::int64_t>>(range->bounds);
            const Type base = fn_.slots.at(input);
            minimum = integer(base, bounds.lower, e.pos);
            maximum = integer(base, bounds.upper, e.pos);
            inclusive = bounds.inclusive;
        }
        const Index low = compare_branch(input, minimum, e.pos, ">=");
        fn_.code[low].target = fn_.code.size();
        const Index high = compare_branch(input, maximum, e.pos, inclusive ? "<=" : "<");
        fn_.code[high].target = fn_.code.size();
        const Index mark = active_.size();
        Index value = input;
        if (!range) {
            value = slot(Type::U8);
            append(Op::NarrowI32U8, e.pos, value, {input});
        }
        copy(result, make_variant(type, 0, {value}, e.pos), e.pos);
        close(mark, e.pos);
        const Index end = append(Op::Jump, e.pos);

        fn_.code[low].otherwise = fn_.code[high].otherwise = fn_.code.size();
        const Type error = types_.lower(detail::checked_error_type(), e.pos);
        const Index file = integer(Type::I64, e.pos.file, e.pos);
        const Index line = integer(Type::I64, e.pos.line, e.pos);
        const Index column = integer(Type::I64, e.pos.column, e.pos);
        const Index problem = make_variant(error, 0, {file, line, column}, e.pos);
        copy(result, make_variant(type, 1, {problem}, e.pos), e.pos);
        close(mark, e.pos);
        fn_.code[end].target = fn_.code.size();
        return result;
    }

    Index propagate(const Expr& e, Scope& scope, Type type) {
        const Expr& operand = e.args.front();
        const Index value = expression(operand, scope);
        if (!live_) return none;
        return unwrap_result(operand, value, type, e.pos);
    }

    Index unwrap_result(const Expr& operand, Index value, Type type, Position pos) {
        const Index tag = pattern_tag(operand, value);
        const Index ok = integer(Type::I32, 0, pos);
        const Index test = compare_branch(tag, ok, pos, "==");

        fn_.code[test].otherwise = fn_.code.size();
        const Index mark = active_.size();
        Index err = value;
        if (fn_.slots.at(value) != fn_.result) {
            const auto& result = *analysis_.exprs.at(&operand).type.structure;
            const Index error = slot(types_.lower(detail::result_error_type(result), pos));
            auto& field = fn_.code[append(Op::TakeField, pos, error, {value})];
            field.target = 1;
            field.integer = 1;
            err = make_variant(fn_.result, 1, {error}, pos);
        }
        exit(err, pos);
        active_.resize(mark);

        fn_.code[test].target = fn_.code.size();
        live_ = true;
        if (type == Type::Unit) return none;
        return take_first_payload(value, type, pos);
    }

    Index take_first_payload(Index value, Type type, Position pos) {
        const Index success = slot(type);
        auto& extract = fn_.code[append(types_.owns(type) ? Op::TakeField : Op::Field, pos, success, {value})];
        extract.target = 1;
        extract.integer = 0;
        return success;
    }

    Index coalesce(const Expr& e, Scope& scope, Type type) {
        const Expr& operand = e.args.front();
        const Index value = expression(operand, scope);
        if (!live_) return none;
        const Index result = slot(type);
        const Index tag = pattern_tag(operand, value);
        const Index some = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(tag, some, e.pos, "==");
        fn_.code[test].target = fn_.code.size();
        copy(result, take_first_payload(value, type, e.pos), e.pos);
        const Index skip = append(Op::Jump, e.pos);
        fn_.code[test].otherwise = fn_.code.size();
        const Index fallback = expression(e.args.back(), scope);
        if (live_) copy(result, fallback, e.pos);
        fn_.code[skip].target = fn_.code.size();
        live_ = true; // 우변이 언제나 반환해도 Some 간선은 계산을 이어 간다.
        return result;
    }

    Index optional_chain(const Expr& e, Scope& scope, Type type) {
        const Expr& receiver = e.args.front();
        const Index carrier = expression(receiver, scope);
        if (!live_) return none;
        const auto& checked = analysis_.exprs.at(&e);
        const auto& input = *analysis_.exprs.at(&receiver).type.structure;
        Scope active{&scope, {}};
        if (checked.propagation_result) {
            const Type payload = types_.lower(detail::result_success_type(input), e.pos);
            active.locals.emplace(std::string(), unwrap_result(receiver, carrier, payload, e.pos));
            return expression(e.args.back(), active);
        }
        const Type payload = types_.lower(detail::option_payload(input), e.pos);
        const Index result = slot(type);
        const Index tag = pattern_tag(receiver, carrier);
        const Index some = integer(Type::I32, 0, e.pos);
        const Index test = compare_branch(tag, some, e.pos, "==");
        fn_.code[test].target = fn_.code.size();
        active.locals.emplace(std::string(), take_first_payload(carrier, payload, e.pos));
        Index value = expression(e.args.back(), active);
        Index skip = none;
        if (live_) {
            if (checked.chain_wraps) value = make_variant(type, 0, {value}, e.pos);
            copy(result, value, e.pos);
            skip = append(Op::Jump, e.pos);
        }
        fn_.code[test].otherwise = fn_.code.size();
        live_ = true; // None 간선은 성공 갈래의 탈출과 무관하다.
        copy(result, make_variant(type, 1, {}, e.pos), e.pos);
        if (skip != none) fn_.code[skip].target = fn_.code.size();
        return result;
    }

    void emit_value_equal(const detail::Type& raw_type, Index a, Index b, Index result, Position pos, bool equal_op) {
        const detail::Type& type = raw_type.referent();
        if (detail::is_unit_enum(type)) {
            const Index ta = pattern_tag(type, a, pos);
            const Index tb = pattern_tag(type, b, pos);
            fn_.code[append(Op::Binary, pos, result, {ta, tb})].text = equal_op ? "==" : "!=";
            return;
        }
        if (detail::is_option(type)) {
            const Index ta = pattern_tag(type, a, pos);
            const Index tb = pattern_tag(type, b, pos);
            const Index same_tag = compare_branch(ta, tb, pos, "==");
            fn_.code[same_tag].target = fn_.code.size();
            const Index some = integer(Type::I32, 0, pos);
            const Index is_some = compare_branch(ta, some, pos, "==");
            fn_.code[is_some].target = fn_.code.size();
            const detail::PatternStep step{&type.structure->variants.front(), 0};
            const Index pa = borrowed_payload(a, step, pos);
            const Index pb = borrowed_payload(b, step, pos);
            emit_value_equal(detail::option_payload(*type.structure), pa, pb, result, pos, equal_op);
            const Index some_end = append(Op::Jump, pos);
            fn_.code[is_some].otherwise = fn_.code.size();
            fn_.code[append(Op::Boolean, pos, result)].integer = equal_op;
            const Index none_end = append(Op::Jump, pos);
            fn_.code[same_tag].otherwise = fn_.code.size();
            fn_.code[append(Op::Boolean, pos, result)].integer = !equal_op;
            fn_.code[some_end].target = fn_.code[none_end].target = fn_.code.size();
            return;
        }
        if (detail::is_checked_result(type)) {
            const Index ta = pattern_tag(type, a, pos);
            const Index tb = pattern_tag(type, b, pos);
            const Index same_tag = compare_branch(ta, tb, pos, "==");
            fn_.code[same_tag].target = fn_.code.size();
            const Index ok = integer(Type::I32, 0, pos);
            const Index is_ok = compare_branch(ta, ok, pos, "==");
            fn_.code[is_ok].target = fn_.code.size();
            const detail::Type& ok_type = detail::result_success_type(*type.structure);
            if (ok_type.kind == detail::Kind::Void) {
                fn_.code[append(Op::Boolean, pos, result)].integer = equal_op;
            } else {
                const detail::PatternStep ok_step{&type.structure->variants.front(), 0};
                const Index pa = borrowed_payload(a, ok_step, pos);
                const Index pb = borrowed_payload(b, ok_step, pos);
                emit_value_equal(ok_type, pa, pb, result, pos, equal_op);
            }
            const Index ok_end = append(Op::Jump, pos);
            fn_.code[is_ok].otherwise = fn_.code.size();
            const detail::PatternStep err_step{&type.structure->variants.at(1), 0};
            const Index ea = borrowed_payload(a, err_step, pos);
            const Index eb = borrowed_payload(b, err_step, pos);
            emit_value_equal(detail::result_error_type(*type.structure), ea, eb, result, pos, equal_op);
            const Index err_end = append(Op::Jump, pos);
            fn_.code[same_tag].otherwise = fn_.code.size();
            fn_.code[append(Op::Boolean, pos, result)].integer = !equal_op;
            fn_.code[ok_end].target = fn_.code[err_end].target = fn_.code.size();
            return;
        }
        fn_.code[append(Op::Binary, pos, result, {a, b})].text = equal_op ? "==" : "!=";
    }

    Index value_comparison(const Expr& e, Scope& scope) {
        Index left = expression(e.args.front(), scope, true);
        if (!live_) return none;
        Index right = expression(e.args.back(), scope, true);
        if (!live_) return none;
        const Index result = slot(Type::Bool);
        emit_value_equal(analysis_.exprs.at(&e.args.front()).type, left, right, result, e.pos, e.text == "==");
        return result;
    }

    Index default_argument(const salus::Function& value, bool predicate) {
        Scope declared;
        const bool previous = std::exchange(default_predicate_, default_predicate_ || predicate);
        const Index caller_scope = std::exchange(visible_, none);
        const Index result = expression(value.default_expression(), declared);
        visible_ = caller_scope;
        default_predicate_ = previous;
        return result;
    }

    Index await_future(const Expr& e, Scope& scope, Type result, const detail::ClosureInfo& closure) {
        const Index source = expression(e.args.front(), scope);
        if (!live_) return none;
        const auto& captures = closure.future->info.fields;
        std::vector<Index> arguments;
        for (std::size_t i = 0; i < captures.size(); ++i) {
            const Type type = types_.lower(captures[i], e.pos);
            const Index argument = slot(type);
            const Op op = types_.owns(type) ? Op::TakeField : Op::Field;
            fn_.code[append(op, e.pos, argument, {source})].target = i;
            arguments.push_back(argument);
        }
        const Index dst = slot(result);
        auto& call = fn_.code[append(Op::Call, e.pos, dst, std::move(arguments))];
        call.target = ids_.at(&closure.body);
        call.local_closure_call = true;
        check(e.pos);
        return dst;
    }

    Index expression(const Expr& e, Scope& scope, bool borrow = false) {
        using K = Expr::Kind;
        using B = detail::Builtin;
        const detail::ExprInfo& meta = analysis_.exprs.at(&e);
        const Type type = types_.lower(meta.type, e.pos);
        if (meta.type.kind == detail::Kind::FnPtr && meta.callee &&
            (e.kind == K::Name || e.kind == K::Closure)) {
            const Index dst = slot(type);
            fn_.code[append(Op::FnRef, e.pos, dst)].target = ids_.at(meta.callee);
            return dst;
        }
        if (e.kind == K::Propagate) return propagate(e, scope, type);
        if (e.kind == K::Coalesce) return coalesce(e, scope, type);
        if (e.kind == K::OptionalChain) return optional_chain(e, scope, type);
        if (e.kind == K::ChainValue) return *scope.find(e.text);
        if (e.kind == K::AsyncMove || e.kind == K::MoveClosure || e.kind == K::Closure) {
            std::vector<Index> captures;
            for (const auto& capture : meta.closure->captures) captures.push_back(*scope.find(capture.name));
            const Index value = slot(type);
            append(Op::MakeStruct, e.pos, value, std::move(captures));
            return value;
        }
        if (e.kind == K::Await && meta.closure) return await_future(e, scope, type, *meta.closure);
        if (e.kind == K::Binary && is_comparison(e.text)) {
            const detail::Type& lhs_type = analysis_.exprs.at(&e.args.front()).type;
            if (detail::is_option(lhs_type) || detail::is_checked_result(lhs_type) || detail::is_unit_enum(lhs_type))
                return value_comparison(e, scope);
        }
        if (meta.builtin == B::TryFromU8) return checked_range(e, scope, type, nullptr);
        if (meta.builtin == B::BoundedRangeNew) {
            // 함수 반환처럼 이탈하는 인자는 범위 검사보다 먼저 실행한다.
            if (meta.type.kind == detail::Kind::Never) return expression(e.args.front(), scope);
            const auto* range = detail::result_success_type(*meta.type.structure).structure->bounded_range();
            return checked_range(e, scope, type, range);
        }
        if (meta.builtin == B::CodeParse) {
            if (meta.type.kind == detail::Kind::Never) return expression(e.args.front(), scope);
            const std::int32_t system = e.text == "loinc::parse" ? 0 : e.text == "snomed::parse" ? 1 : 2;
            return code_parse(e, scope, type, system);
        }
        if (meta.builtin == B::BoundedRangeFromStr) {
            if (meta.type.kind == detail::Kind::Never) return expression(e.args.front(), scope);
            const auto* range = detail::result_success_type(*meta.type.structure).structure->bounded_range();
            return bounded_range_from_str(e, scope, type, *range);
        }
        if (meta.unit_result_argument) {
            const Index value = expression(e.args.front(), scope);
            return live_ && meta.variant ? make_variant(type, meta.variant->tag, {}, e.pos) : value;
        }
        if (meta.variant || e.kind == K::Construct || e.kind == K::Tuple) {
            const Index header = meta.variant ? 1 : 0;
            const Index explicit_count = e.args.size() - e.update_base.has_value();
            std::vector<Index> fields(header + explicit_count + meta.inherited_fields.size());
            if (meta.variant) {
                fields[0] = slot(Type::I32);
                fn_.code[append(Op::Integer, e.pos, fields[0])].integer = meta.variant->tag;
            }
            for (Index i = 0; i < explicit_count; ++i) {
                const Index value = expression(e.args[i], scope);
                if (!live_) return none;
                fields.at(header + meta.field_indices.at(i)) = value;
            }
            if (e.update_base) {
                const Expr& base = e.args.back();
                const Index source = expression(base, scope, true);
                if (!live_) return none;
                const auto& layout = analysis_.exprs.at(&base).type.referent().structure->fields;
                for (const auto index : meta.inherited_fields) {
                    const Type field_type = types_.lower(layout.at(index), base.pos);
                    const Index field = slot(field_type);
                    const auto op = types_.owns(field_type) ? Op::TakeField : Op::Field;
                    fn_.code[append(op, base.pos, field, {source})].target = index;
                    fields.at(index) = field;
                }
            }
            const Index dst = slot(type);
            const Index at = append(Op::MakeStruct, e.pos, dst, std::move(fields));
            if (meta.variant) fn_.code[at].integer = meta.variant->tag;
            return dst;
        }
        if (meta.i8_literal || meta.i16_literal || meta.char_literal) {
            const Index dst = slot(type);
            fn_.code[append(Op::Integer, e.pos, dst)].integer =
                meta.i8_literal ? static_cast<std::int64_t>(*meta.i8_literal) :
                meta.i16_literal ? static_cast<std::int64_t>(*meta.i16_literal) :
                static_cast<std::int64_t>(*meta.char_literal);
            return dst;
        }
        if (meta.i64_literal) {
            const Index dst = slot(type);
            fn_.code[append(Op::Integer, e.pos, dst)].integer = *meta.i64_literal;
            return dst;
        }
        if (meta.i32_literal || meta.unsigned_literal) {
            const Index dst = slot(type);
            const Index at = append(Op::Integer, e.pos, dst);
            fn_.code[at].integer = meta.unsigned_literal
                ? static_cast<std::int64_t>(*meta.unsigned_literal) : *meta.i32_literal;
            return dst;
        }
        if (meta.f32_literal) return float32(*meta.f32_literal, e.pos);
        if (meta.explicit_nonfinite) {
            const Index dst = slot(type);
            auto& value = fn_.code[append(Op::ExplicitNonfinite, e.pos, dst)];
            if (type == Type::F32) value.number32 = std::get<float>(meta.constant_scalar);
            else value.number = std::get<double>(meta.constant_scalar);
            return dst;
        }
        if (meta.constant) {
            const Index dst = slot(type);
            if (const auto* number = std::get_if<double>(&meta.constant_scalar))
                fn_.code[append(Op::Float, e.pos, dst)].number = *number;
            else if (const auto* number = std::get_if<float>(&meta.constant_scalar))
                fn_.code[append(Op::Float, e.pos, dst)].number32 = *number;
            else if (const auto* boolean = std::get_if<bool>(&meta.constant_scalar))
                fn_.code[append(Op::Boolean, e.pos, dst)].integer = *boolean;
            else
                fn_.code[append(Op::String, e.pos, dst)].text = std::get<std::string>(meta.constant_scalar);
            return dst;
        }
        switch (e.kind) {
        case K::Block: {
            Scope local{&scope, {}};
            return statements(e.body, local, type, e.pos, meta.type.is_borrowed_value());
        }
        case K::Assign: {
            const Expr& target = e.args.front();
            if (target.kind == K::Unary && target.text == "*") {
                const detail::Type& inner_dt = analysis_.exprs.at(&target.args.front()).type;
                const auto& checked = analysis_.exprs.at(&target);
                const Type bound = types_.lower(checked.type, target.pos);
                if (inner_dt.kind == detail::Kind::RawPtr) {
                    const Index ptr_slot = expression(target.args.front(), scope, true);
                    if (!live_) return none;
                    Index left = none;
                    if (e.text != "=") {
                        left = slot(bound);
                        append(Op::RawPtrRead, target.pos, left, {ptr_slot});
                    }
                    Index value = expression(e.args[1], scope);
                    if (!live_) return none;
                    if (left != none) {
                        const Index result = slot(bound);
                        fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                        value = result;
                    }
                    append(Op::RawPtrWrite, e.pos, none, {ptr_slot, value});
                    return none;
                }
                Index ref_slot = expression(target.args.front(), scope, true);
                if (!live_) return none;
                if (!inner_dt.is_ref() && engine_detail::is_box(inner_dt)) {
                    const Index box_ref = slot(types_.ref_slot_type(bound, true), true);
                    fn_.code[append(Op::RefField, target.pos, box_ref, {ref_slot})].target = 0;
                    ref_slot = box_ref;
                }
                Index left = none;
                if (e.text != "=") {
                    left = slot(bound);
                    append(Op::RefRead, target.pos, left, {ref_slot});
                }
                Index value = expression(e.args[1], scope);
                if (!live_) return none;
                if (left != none) {
                    const Index result = slot(bound);
                    fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                    value = result;
                }
                append(Op::RefWrite, e.pos, none, {ref_slot, value});
                return none;
            }
            const bool field = target.kind == K::Field;
            const bool indexed = target.kind == K::Index;
            const auto& checked = analysis_.exprs.at(&target);
            const Index local = (field || indexed) ? none : *scope.find(target.text);
            const Type bound = (field || indexed) ? types_.lower(checked.type, target.pos) : fn_.slots.at(local);
            if (indexed) {
                std::vector<const Expr*> steps;
                const Expr* root_expr = &target;
                while (root_expr->kind == K::Field || root_expr->kind == K::Index) {
                    steps.push_back(root_expr);
                    root_expr = &root_expr->args.front();
                }
                std::reverse(steps.begin(), steps.end());
                const bool has_box_deref = std::ranges::any_of(steps, [&](const Expr* s) {
                    return analysis_.exprs.at(s).box_deref_depth > 0;
                });
                const bool star_box = root_expr->kind == K::Unary && root_expr->text == "*" &&
                    !analysis_.exprs.at(&root_expr->args.front()).type.is_ref() &&
                    engine_detail::is_box(analysis_.exprs.at(&root_expr->args.front()).type);
                const bool use_ref_chain = has_box_deref || star_box ||
                    (root_expr->kind == K::Unary && root_expr->text == "*" &&
                     analysis_.exprs.at(&root_expr->args.front()).type.kind == detail::Kind::Ref &&
                     !uses_borrowed_struct_mir(analysis_.exprs.at(&root_expr->args.front()).type));
                if (use_ref_chain) {
                    Index cur_ref = none;
                    detail::Type cur_dt;
                    if (root_expr->kind == K::Unary && root_expr->text == "*") {
                        cur_ref = expression(root_expr->args.front(), scope, true);
                        cur_dt = analysis_.exprs.at(&root_expr->args.front()).type;
                        if (!live_) return none;
                        if (star_box) {
                            cur_dt = engine_detail::box_payload(cur_dt);
                            const Index next_ref = slot(types_.ref_slot_type(types_.lower(cur_dt, root_expr->pos), true), true);
                            fn_.code[append(Op::RefField, root_expr->pos, next_ref, {cur_ref})].target = 0;
                            cur_ref = next_ref;
                        }
                    } else if (root_expr->kind == K::Name) {
                        cur_ref = *scope.find(root_expr->text);
                        cur_dt = analysis_.exprs.at(root_expr).type;
                    } else {
                        cur_ref = expression(*root_expr, scope, true);
                        cur_dt = analysis_.exprs.at(root_expr).type;
                        if (!live_) return none;
                    }
                    for (const Expr* step : steps) {
                        const auto& step_info = analysis_.exprs.at(step);
                        for (std::size_t d = 0; d < step_info.box_deref_depth; ++d) {
                            cur_dt = engine_detail::box_payload(cur_dt.referent());
                            const Index peeled_ref = slot(types_.ref_slot_type(types_.lower(cur_dt, step->pos), true), true);
                            fn_.code[append(Op::RefField, step->pos, peeled_ref, {cur_ref})].target = 0;
                            cur_ref = peeled_ref;
                        }
                        const Type step_elem = types_.lower(step_info.type, step->pos);
                        const Index next_ref = slot(types_.ref_slot_type(step_elem, true), true);
                        if (step->kind == K::Field) {
                            fn_.code[append(Op::RefField, step->pos, next_ref, {cur_ref})].target = step_info.field_index;
                        } else {
                            const Index idx = expression(step->args[1], scope);
                            if (!live_) return none;
                            fn_.code[append(Op::RefIndex, step->pos, next_ref, {cur_ref, idx})].integer = 1;
                        }
                        cur_ref = next_ref;
                        cur_dt = step_info.type;
                    }
                    Index left = none;
                    if (e.text != "=") {
                        left = slot(bound);
                        append(Op::RefRead, target.pos, left, {cur_ref});
                    }
                    Index value = expression(e.args[1], scope);
                    if (!live_) return none;
                    if (left != none) {
                        const Index result = slot(bound);
                        fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                        value = result;
                    }
                    append(Op::RefWrite, e.pos, none, {cur_ref, value});
                    return none;
                }
                const Index root_slot = (root_expr->kind == K::Unary && root_expr->text == "*")
                    ? expression(root_expr->args.front(), scope, true)
                    : *scope.find(root_expr->text);
                if (!live_) return none;
                std::vector<Index> containers(steps.size(), none);
                std::vector<Index> indices(steps.size(), none);
                containers[0] = root_slot;
                for (std::size_t k = 0; k + 1 < steps.size(); ++k) {
                    const Expr& step = *steps[k];
                    const auto& step_info = analysis_.exprs.at(&step);
                    const Type step_type = types_.lower(step_info.type, step.pos);
                    const Index next_slot = slot(step_type, true);
                    if (step.kind == K::Field) {
                        fn_.code[append(Op::Field, step.pos, next_slot, {containers[k]})].target = step_info.field_index;
                    } else {
                        indices[k] = expression(step.args[1], scope);
                        if (!live_) return none;
                        const auto& seq = analysis_.exprs.at(&step.args.front()).type.referent();
                        const Op get_op = seq.kind == detail::Kind::Slice ? Op::SliceIndex
                            : ((seq.kind == detail::Kind::Struct && seq.structure->is_vector())
                                ? Op::VecIndex : Op::IndexArray);
                        append(get_op, step.pos, next_slot, {containers[k], indices[k]});
                    }
                    containers[k + 1] = next_slot;
                }
                const std::size_t leaf = steps.size() - 1;
                indices[leaf] = expression(target.args[1], scope);
                if (!live_) return none;
                Index left = none;
                if (e.text != "=") {
                    left = slot(bound, true);
                    const auto& seq = analysis_.exprs.at(&target.args.front()).type.referent();
                    const Op get_op = seq.kind == detail::Kind::Slice ? Op::SliceIndex
                        : ((seq.kind == detail::Kind::Struct && seq.structure->is_vector())
                            ? Op::VecIndex : Op::IndexArray);
                    append(get_op, target.pos, left, {containers[leaf], indices[leaf]});
                }
                Index value = expression(e.args[1], scope);
                if (!live_) return none;
                if (left != none) {
                    const Index result = slot(bound);
                    fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                    value = result;
                }
                Index written = value;
                for (std::size_t k = steps.size(); k-- > 0; ) {
                    const Expr& step = *steps[k];
                    if (step.kind == K::Field) {
                        const auto& step_info = analysis_.exprs.at(&step);
                        fn_.code[append(Op::StoreField, e.pos, none, {containers[k], written})].target = step_info.field_index;
                        break;
                    }
                    const auto& seq = analysis_.exprs.at(&step.args.front()).type.referent();
                    if (seq.kind == detail::Kind::Slice) {
                        append(Op::SliceSet, step.pos, none, {containers[k], indices[k], written});
                        break;
                    }
                    if (seq.kind == detail::Kind::Struct && seq.structure->is_vector()) {
                        append(Op::VecSet, step.pos, none, {containers[k], indices[k], written});
                        break;
                    }
                    const Type arr_type = fn_.slots.at(containers[k]);
                    if (types_.owns(arr_type)) {
                        append(Op::ArraySet, step.pos, none, {containers[k], indices[k], written});
                        break;
                    }
                    const Index dst = (k == 0) ? root_slot : slot(arr_type);
                    append(Op::ArraySet, step.pos, dst, {containers[k], indices[k], written});
                    if (k == 0) break;
                    written = dst;
                }
                return none;
            }
            if (field) {
                const Index receiver = lower_method_receiver(target, scope, true);
                if (!live_) return none;
                Index left = none;
                if (e.text != "=") {
                    left = slot(bound, true);
                    fn_.code[append(Op::Field, target.pos, left, {receiver})].target = checked.field_index;
                }
                Index value = expression(e.args[1], scope);
                if (!live_) return none;
                if (left != none) {
                    const Index result = slot(bound);
                    fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                    value = result;
                }
                fn_.code[append(Op::StoreField, e.pos, none, {receiver, value})].target = checked.field_index;
                return none;
            }
            const Index left = e.text == "=" ? none : expression(target, scope);
            Index value = expression(e.args[1], scope);
            if (!live_) return none;
            if (left != none) {
                const Index result = slot(bound);
                fn_.code[append(Op::Binary, e.pos, result, {left, value})].text = e.text.substr(0, e.text.size() - 1);
                value = result;
            }
            if (types_.owns(bound) && !checked.type.is_borrowed_value()) append(Op::Drop, e.pos, none, {local});
            append(Op::Bind, e.pos, local, {value});
            return none;
        }
        case K::If: return branch(e, scope, type, meta.type.is_borrowed_value());
        case K::While: case K::WhileLet: return while_loop(e, scope);
        case K::For: return for_loop(e, scope);
        case K::Loop: return loop_expression(e, scope, type, meta.type.is_borrowed_value());
        case K::Break: case K::Continue: return loop_jump(e, scope);
        case K::Return: {
            const Index value = e.args.empty() ? none : expression(e.args.front(), scope);
            if (live_) exit(value, e.pos);
            return none;
        }
        case K::Match: case K::IfLet: return match(e, scope, type, meta.type.is_borrowed_value());
        case K::Await: return expression(e.args.front(), scope);
        case K::Scope: case K::Timeout: return task_scope(e, scope);
        case K::Name: {
            const Index* local = scope.find(e.text);
            if (!local) throw std::logic_error("checked local missing during MIR lowering");
            const bool borrowed_val = meta.type.is_borrowed_value();
            // Copy var를 쓸 수 있는 이후 피연산자를 평가하기 전에 그 값을 포착한다.
            if ((types_.owns(type) && !borrow && !borrowed_val) ||
                (!types_.owns(type) && meta.mutable_binding) ||
                (borrowed_val && meta.mutable_binding)) {
                const Index value = slot(type, borrowed_val);
                copy(value, *local, e.pos);
                return value;
            }
            return *local;
        }
        case K::Unit: return none;
        case K::CodeLiteral: {
            const Index dst = slot(type);
            fn_.code[append(Op::String, e.pos, dst)].text = e.args.front().text;
            return dst;
        }
        case K::Char: {
            const Index dst = slot(type);
            fn_.code[append(Op::Integer, e.pos, dst)].integer = static_cast<std::int64_t>(e.char_value);
            return dst;
        }
        case K::Number: case K::String: case K::Boolean: {
            const Index dst = slot(type);
            const Op op = e.kind == K::Number ? Op::Float : e.kind == K::String ? Op::String : Op::Boolean;
            Instruction& i = fn_.code[append(op, e.pos, dst)];
            if (op == Op::Float) {
                i.number = meta.number;
                i.number32 = meta.number32;
            }
            if (op == Op::String) i.text = e.text;
            if (op == Op::Boolean) i.integer = e.text == "true";
            return dst;
        }
        case K::Binary:
            if (is_short_circuit(e.text)) return logical(e, scope);
            break;
        case K::Unary: case K::Cast: case K::Call: case K::Method:
        case K::Array: case K::Repeat: case K::Index: case K::Range: case K::Construct: case K::Tuple:
        case K::Field: case K::Format: break;
        default: unsupported(e.pos, "this expression");
        }

        if (meta.builtin == B::CellNew) return expression(e.args.front(), scope);
        if (meta.builtin == B::StringFrom) {
            const Index source = expression(e.args.front(), scope, true);
            if (!live_) return none;
            const Index owned = slot(type);
            copy(owned, source, e.pos);
            return owned;
        }
        if (e.kind == K::Unary && e.text == "*") {
            const detail::Type& inner_detail = analysis_.exprs.at(&e.args.front()).type;
            if (inner_detail.kind == detail::Kind::RawPtr) {
                const Index ptr_slot = expression(e.args.front(), scope, true);
                if (!live_) return none;
                const Index dst = slot(type);
                append(Op::RawPtrRead, e.pos, dst, {ptr_slot});
                return dst;
            }
            if (!inner_detail.is_ref() && engine_detail::is_box(inner_detail)) {
                if (engine_detail::is_copy_type(meta.type)) {
                    const Index box_slot = expression(e.args.front(), scope, true);
                    if (!live_) return none;
                    const Index ref_slot = slot(types_.ref_slot_type(type, false), true);
                    fn_.code[append(Op::RefField, e.pos, ref_slot, {box_slot})].target = 0;
                    const Index dst = slot(type);
                    append(Op::RefRead, e.pos, dst, {ref_slot});
                    return dst;
                }
                const Index box_slot = expression(e.args.front(), scope);
                if (!live_) return none;
                const Index dst = slot(type);
                const Op op = types_.owns(type) ? Op::TakeField : Op::Field;
                fn_.code[append(op, e.pos, dst, {box_slot})].target = 0;
                return dst;
            }
            if (inner_detail.kind == detail::Kind::Ref) {
                const Index ref_slot = expression(e.args.front(), scope, true);
                if (!live_) return none;
                const Index dst = slot(type);
                append(Op::RefRead, e.pos, dst, {ref_slot});
                return dst;
            }
            return expression(e.args.front(), scope);
        }
        if (e.kind == K::Unary && (e.text == "&" || e.text == "&mut")) {
            if (meta.type.kind == detail::Kind::Slice ||
                meta.slice_source != detail::ExprInfo::SliceSource::None)
                return lower_slice_borrow(e, scope, meta);
            const bool is_mut = e.text == "&mut";
            const Expr& operand = e.args.front();
            if (meta.type.is_cell_ref()) {
                const Index local = *scope.find(operand.text);
                if (fn_.slots.at(local) == Type::CellRef) return local;
                const Index address = slot(Type::CellRef);
                append(Op::CellAddress, e.pos, address, {local});
                return address;
            }
            if (meta.type.is_str_ref() || meta.type.kind == detail::Kind::Text)
                return expression(operand, scope, true);
            if (operand.kind == K::Unary && operand.text == "*") {
                std::vector<const Expr*> stars;
                const Expr* base = &operand;
                while (base->kind == K::Unary && base->text == "*") {
                    stars.push_back(base);
                    base = &base->args.front();
                }
                std::reverse(stars.begin(), stars.end());
                Index cur = expression(*base, scope, true);
                if (!live_) return none;
                detail::Type cur_dt = analysis_.exprs.at(base).type;
                for (std::size_t i = 0; i < stars.size(); ++i) {
                    const bool last = (i + 1 == stars.size());
                    const Expr* star = stars[i];
                    if (cur_dt.is_ref()) {
                        cur_dt = engine_detail::strip_borrow(cur_dt);
                        if (!last && fn_.slots.at(cur).kind == Type::Ref && cur_dt.is_ref()) {
                            const Index next = slot(types_.lower(cur_dt, star->pos), true);
                            append(Op::RefRead, star->pos, next, {cur});
                            cur = next;
                        }
                    } else if (engine_detail::is_box(cur_dt)) {
                        cur_dt = engine_detail::box_payload(cur_dt);
                        if (last && uses_borrowed_struct_mir(meta.type) &&
                            fn_.slots.at(cur).kind == Type::Struct) {
                            const Index dst = slot(type, true);
                            fn_.code[append(Op::Field, star->pos, dst, {cur})].target = 0;
                            cur = dst;
                        } else if (last && !uses_borrowed_struct_mir(meta.type)) {
                            const Index dst = slot(type, true);
                            fn_.code[append(Op::RefField, star->pos, dst, {cur})].target = 0;
                            cur = dst;
                        } else {
                            const Index next = slot(
                                types_.ref_slot_type(types_.lower(cur_dt, star->pos), is_mut), true);
                            fn_.code[append(Op::RefField, star->pos, next, {cur})].target = 0;
                            cur = next;
                        }
                    }
                }
                if (fn_.slots.at(cur) == type) return cur;
                const Index dst = slot(type, true);
                if (fn_.slots.at(cur).kind == Type::Ref && uses_borrowed_struct_mir(meta.type)) {
                    append(Op::RefRead, e.pos, dst, {cur});
                } else {
                    copy(dst, cur, e.pos);
                }
                return dst;
            }
            if (uses_borrowed_struct_mir(meta.type)) {
                if (is_mut && operand.kind == K::Index) {
                    const detail::Type& arr_dt = analysis_.exprs.at(&operand.args.front()).type.referent();
                    if (arr_dt.kind == detail::Kind::Array && operand.args.front().kind == K::Name) {
                        const Index local = *scope.find(operand.args.front().text);
                        if (!types_.owns(fn_.slots.at(local)) && fn_.slots.at(local).kind == Type::Array) {
                            append(Op::ArrayDetach, operand.pos, local, {local});
                        }
                    }
                }
                return expression(operand, scope, true);
            }
            if (operand.kind == K::Name) {
                const Index local = *scope.find(operand.text);
                if (fn_.slots.at(local).kind == Type::Ref) {
                    if (fn_.slots.at(local) == type) return local;
                    const Index dst = slot(type, true);
                    copy(dst, local, e.pos);
                    return dst;
                }
                if (is_mut && analysis_.exprs.at(&operand).type.kind == detail::Kind::Array &&
                    !types_.owns(fn_.slots.at(local)) && fn_.slots.at(local).kind == Type::Array) {
                    append(Op::ArrayDetach, operand.pos, local, {local});
                }
                const Index dst = slot(type, true);
                append(Op::RefAddress, e.pos, dst, {local});
                return dst;
            }
            if (operand.kind == K::Field || operand.kind == K::Index) {
                std::vector<const Expr*> steps;
                const Expr* root_expr = &operand;
                while (root_expr->kind == K::Field || root_expr->kind == K::Index) {
                    steps.push_back(root_expr);
                    root_expr = &root_expr->args.front();
                }
                std::reverse(steps.begin(), steps.end());
                Index cur = none;
                detail::Type cur_dt;
                if (root_expr->kind == K::Name) {
                    cur = *scope.find(root_expr->text);
                    cur_dt = analysis_.exprs.at(root_expr).type;
                    const detail::Type& root_dt = cur_dt.referent();
                    if (is_mut && root_dt.kind == detail::Kind::Array &&
                        !types_.owns(fn_.slots.at(cur)) && fn_.slots.at(cur).kind == Type::Array) {
                        append(Op::ArrayDetach, root_expr->pos, cur, {cur});
                    }
                } else if (root_expr->kind == K::Unary && root_expr->text == "*") {
                    cur = expression(root_expr->args.front(), scope, true);
                    cur_dt = analysis_.exprs.at(&root_expr->args.front()).type;
                    if (!live_) return none;
                    if (!cur_dt.is_ref() && engine_detail::is_box(cur_dt)) {
                        cur_dt = engine_detail::box_payload(cur_dt);
                        const Index unwrapped_ref = slot(types_.ref_slot_type(types_.lower(cur_dt, root_expr->pos), is_mut), true);
                        fn_.code[append(Op::RefField, root_expr->pos, unwrapped_ref, {cur})].target = 0;
                        cur = unwrapped_ref;
                    }
                } else {
                    cur = expression(*root_expr, scope, true);
                    cur_dt = analysis_.exprs.at(root_expr).type;
                    if (!live_) return none;
                }
                for (std::size_t k = 0; k < steps.size(); ++k) {
                    const Expr& step = *steps[k];
                    const auto& step_info = analysis_.exprs.at(&step);
                    for (std::size_t d = 0; d < step_info.box_deref_depth; ++d) {
                        cur_dt = engine_detail::box_payload(cur_dt.referent());
                        const Index peeled_ref = slot(types_.ref_slot_type(types_.lower(cur_dt, step.pos), is_mut), true);
                        fn_.code[append(Op::RefField, step.pos, peeled_ref, {cur})].target = 0;
                        cur = peeled_ref;
                    }
                    const bool last = k + 1 == steps.size();
                    const Type step_type = types_.lower(step_info.type, step.pos);
                    const Index dst = last ? slot(type, true) : slot(types_.ref_slot_type(step_type, is_mut), true);
                    if (step.kind == K::Field) {
                        if (is_mut && step_info.type.kind == detail::Kind::Array &&
                            !types_.owns(step_type) && fn_.slots.at(cur).kind != Type::Ref) {
                            const Index cur_arr = slot(step_type, true);
                            fn_.code[append(Op::Field, step.pos, cur_arr, {cur})].target = step_info.field_index;
                            const Index det = slot(step_type);
                            append(Op::ArrayDetach, step.pos, det, {cur_arr});
                            fn_.code[append(Op::StoreField, step.pos, none, {cur, det})].target = step_info.field_index;
                        }
                        fn_.code[append(Op::RefField, step.pos, dst, {cur})].target = step_info.field_index;
                    } else {
                        const Index idx_slot = expression(step.args[1], scope);
                        if (!live_) return none;
                        fn_.code[append(Op::RefIndex, step.pos, dst, {cur, idx_slot})].integer = is_mut ? 1 : 0;
                    }
                    cur = dst;
                    cur_dt = step_info.type;
                }
                return cur;
            }
            unsupported(e.pos, "this reference place expression");
        }
        // get의 정수 사본은 다음 인자의 set과 독립적이다.
        if (meta.method == detail::Method::CellGet) {
            const Index receiver = *scope.find(e.args.front().text);
            const Index result = slot(type);
            if (fn_.slots.at(receiver) == Type::CellRef) append(Op::CellRead, e.pos, result, {receiver});
            else copy(result, receiver, e.pos);
            return result;
        }
        if (meta.method == detail::Method::CellSet) {
            const Index receiver = *scope.find(e.args.front().text);
            const Index value = expression(e.args[1], scope);
            if (live_) {
                if (fn_.slots.at(receiver) == Type::CellRef) {
                    append(Op::CellWrite, e.pos, none, {receiver, value});
                } else {
                    if (types_.owns(fn_.slots.at(receiver))) {
                        append(Op::Drop, e.pos, none, {receiver});
                    }
                    append(Op::Bind, e.pos, receiver, {value});
                }
            }
            return none;
        }
        if (meta.method == detail::Method::CellReplace) {
            const Index receiver = *scope.find(e.args.front().text);
            const Index value = expression(e.args[1], scope);
            if (!live_) return none;
            const Index result = slot(type);
            if (fn_.slots.at(receiver) == Type::CellRef) {
                append(Op::CellSwap, e.pos, result, {receiver, value});
            } else {
                copy(result, receiver, e.pos);
                append(Op::Bind, e.pos, receiver, {value});
            }
            return result;
        }
        if (meta.method == detail::Method::CellIntoInner) {
            const Index receiver = *scope.find(e.args.front().text);
            const Index result = slot(type);
            copy(result, receiver, e.pos);
            return result;
        }
        if (meta.method == detail::Method::VecRetain) return vector_retain(e, scope, meta);
        if (meta.method == detail::Method::PhiMap) return phi_map(e, scope, meta);
        if (meta.method == detail::Method::OptionMap) return option_map(e, scope, meta);
        if (meta.method == detail::Method::OptionIsSome) return variant_tag_check(e, scope, true);
        if (meta.method == detail::Method::OptionIsNone) return variant_tag_check(e, scope, false);
        if (meta.method == detail::Method::OptionUnwrapOr) return variant_unwrap_or(e, scope, meta);
        if (meta.method == detail::Method::OptionAndThen) return option_and_then(e, scope, meta);
        if (meta.method == detail::Method::ResultMap) return result_map(e, scope, meta);
        if (meta.method == detail::Method::ResultMapOr) return result_map_or(e, scope, meta);
        if (meta.method == detail::Method::ResultIsOk) return variant_tag_check(e, scope, true);
        if (meta.method == detail::Method::ResultIsErr) return variant_tag_check(e, scope, false);
        if (meta.method == detail::Method::ResultUnwrapOr) return variant_unwrap_or(e, scope, meta);
        if (meta.method == detail::Method::ResultAndThen) return result_and_then(e, scope, meta);
        if (meta.method == detail::Method::ResultMapErr) return result_map_err(e, scope, meta);
        if (meta.method == detail::Method::VecMap) return vector_map(e, scope, meta);
        if (meta.method == detail::Method::VecFilter) return vector_filter(e, scope, meta);
        if (meta.method == detail::Method::VecClone || meta.method == detail::Method::OptionClone ||
            meta.method == detail::Method::PhiClone || meta.method == detail::Method::BoxClone)
            return cloned_receiver(e, scope);
        if (meta.method == detail::Method::VecIsEmpty) return vector_is_empty(e, scope);
        if (meta.method == detail::Method::VecPop) return vector_pop(e, scope, meta);
        if (meta.method == detail::Method::SliceLen) return slice_len(e, scope);
        if (meta.method == detail::Method::SliceIsEmpty) return slice_is_empty(e, scope);
        if (meta.method == detail::Method::SliceGet) return slice_get(e, scope, meta);
        if (meta.method == detail::Method::SliceFirst) return slice_first_or_last(e, scope, meta, true);
        if (meta.method == detail::Method::SliceLast) return slice_first_or_last(e, scope, meta, false);
        if (meta.method == detail::Method::VecClear) return vector_clear(e, scope);
        if (meta.method == detail::Method::VecFold) return vector_fold(e, scope, meta);
        if (meta.method == detail::Method::VecAny) return vector_quantifier(e, scope, meta, true);
        if (meta.method == detail::Method::VecAll) return vector_quantifier(e, scope, meta, false);
        if (meta.method == detail::Method::CheckedConvert || meta.method == detail::Method::RoundConvert)
            return integer_unit_convert(e, scope, type, meta);
        if (meta.method == detail::Method::SecretIsEmpty) {
            const Index recv = lower_method_receiver(e, scope, true);
            if (!live_) return none;
            const Index len = slot(Type::I32);
            append(Op::SecretByteLen, e.pos, len, {recv});
            const Index zero = integer(Type::I32, 0, e.pos);
            const Index out = slot(Type::Bool);
            fn_.code[append(Op::Binary, e.pos, out, {len, zero})].text = "==";
            return out;
        }
        if (e.kind == K::Call && meta.builtin == B::PatientIdFromPhi) {
            Index phi = expression(e.args[0], scope, true);
            if (!live_) return none;
            if (fn_.slots.at(phi).kind == Type::Ref) {
                const Index unwrapped = slot(Type::Phi);
                append(Op::RefRead, e.pos, unwrapped, {phi});
                phi = unwrapped;
            }
            const Index out = slot(Type::PatientId);
            append(Op::PatientIdNew, e.pos, out, {phi});
            return out;
        }
        if (e.kind == K::Call && (meta.builtin == B::PhiAggregateCount || meta.builtin == B::PhiAggregateSumI32)) {
            const bool is_sum = meta.builtin == B::PhiAggregateSumI32;
            const Index slice = expression(e.args[0], scope, true);
            if (!live_) return none;
            const Index min_cohort = expression(e.args[1], scope);
            if (!live_) return none;
            const Index result = slot(type);
            const Index len = slot(Type::I32);
            append(Op::SliceLen, e.pos, len, {slice});
            const Index zero = integer(Type::I32, 0, e.pos);
            const Index ok_min = compare_branch(min_cohort, zero, e.pos, ">");
            fn_.code[ok_min].target = fn_.code.size();
            const Index ok_len = compare_branch(len, min_cohort, e.pos, ">=");
            fn_.code[ok_len].target = fn_.code.size();
            const Index ok_mark = active_.size();
            Index value_slot = len;
            if (is_sum) {
                const Index acc = slot(Type::I32);
                const Index idx = slot(Type::I32);
                const Index one = integer(Type::I32, 1, e.pos);
                copy(acc, zero, e.pos);
                copy(idx, zero, e.pos);
                const Index head = fn_.code.size();
                const Index loop_br = compare_branch(idx, len, e.pos, "<");
                fn_.code[loop_br].target = fn_.code.size();
                const Index elem = slot(Type::I32);
                append(Op::SliceIndex, e.pos, elem, {slice, idx});
                const Index next_acc = slot(Type::I32);
                fn_.code[append(Op::Binary, e.pos, next_acc, {acc, elem})].text = "+";
                copy(acc, next_acc, e.pos);
                const Index next_idx = slot(Type::I32);
                fn_.code[append(Op::Binary, e.pos, next_idx, {idx, one})].text = "+";
                copy(idx, next_idx, e.pos);
                fn_.code[append(Op::Jump, e.pos)].target = head;
                fn_.code[loop_br].otherwise = fn_.code.size();
                value_slot = acc;
            }
            const Index some_val = make_variant(type, 0, {value_slot}, e.pos);
            copy(result, some_val, e.pos);
            close(ok_mark, e.pos);
            const Index skip = append(Op::Jump, e.pos);
            const Index none_at = fn_.code.size();
            fn_.code[ok_min].otherwise = none_at;
            fn_.code[ok_len].otherwise = none_at;
            const Index empty_mark = active_.size();
            const Index none_val = make_variant(type, 1, {}, e.pos);
            copy(result, none_val, e.pos);
            close(empty_mark, e.pos);
            fn_.code[skip].target = fn_.code.size();
            live_ = true;
            return result;
        }

        // 다음 피연산자를 낮추기 전에 한 피연산자를 완료한다. 인자나 블록 식 안에
        // 중첩된 조기 반환도 포함한다.
        std::vector<Index> args;
        if (meta.method == detail::Method::Spawn || meta.method == detail::Method::SpawnJob) {
            args.push_back(expression(e.args.front(), scope, true));
            const Expr& call = e.args.at(1);
            const auto& checked = analysis_.exprs.at(&call);
            args.resize(1 + call.args.size() + checked.default_arguments.size());
            for (Index n = 0; n < call.args.size(); ++n) {
                args[1 + checked.argument_slot(n)] = expression(call.args[n], scope);
                if (!live_) return none;
            }
            for (const auto& [slot, value] : checked.default_arguments) {
                args[1 + slot] = default_argument(*value, checked.predicate_call);
                if (!live_) return none;
            }
            const Op op = meta.method == detail::Method::SpawnJob ? Op::SpawnJob : Op::Spawn;
            if (op == Op::SpawnJob) {
                Index priority;
                if (e.args.size() == 3) {
                    priority = expression(e.args[2], scope);
                    if (!live_) return none;
                } else {
                    priority = slot(Type::I32);
                    fn_.code[append(Op::Integer, e.pos, priority)].integer = static_cast<int>(JobPriority::Normal);
                }
                args.push_back(priority);
            }
            const Index at = append(op, e.pos, none, std::move(args));
            fn_.code[at].target = ids_.at(checked.callee);
            fn_.code[at].local_closure_call = checked.callee->local;
            remember_call_requirements(fn_, call, checked);
            check(e.pos);
            return none;
        }
        if (e.kind == K::Call && meta.builtin == B::TaskSupervise) {
            const Index max_r = expression(e.args[0], scope);
            if (!live_) return none;
            const Index win_t = expression(e.args[1], scope);
            if (!live_) return none;
            const Expr& child = e.args[2];
            const detail::ExprInfo& checked = analysis_.exprs.at(&child);
            std::vector<Index> sup_args;
            sup_args.push_back(max_r);
            sup_args.push_back(win_t);
            const std::size_t param_count = child.args.size() + checked.default_arguments.size();
            sup_args.resize(2 + param_count);
            for (Index n = 0; n < child.args.size(); ++n) {
                sup_args[2 + checked.argument_slot(n)] = expression(child.args[n], scope);
                if (!live_) return none;
            }
            for (const auto& [slot_idx, value] : checked.default_arguments) {
                sup_args[2 + slot_idx] = default_argument(*value, checked.predicate_call);
                if (!live_) return none;
            }
            const Index dst = slot(Type::Bool);
            const Index at = append(Op::Supervise, e.pos, dst, std::move(sup_args));
            fn_.code[at].target = ids_.at(meta.callee);
            fn_.code[at].secondary_target = ids_.at(meta.secondary_callee);
            remember_call_requirements(fn_, child, checked);
            check(e.pos);
            return dst;
        }
        if (meta.indirect_call) {
            Index fn_slot = none;
            std::size_t arg_offset = 0;
            const detail::FnPtrSig* fp_sig = nullptr;
            if (e.indirect_call) {
                fn_slot = expression(e.args[0], scope);
                if (!live_) return none;
                fp_sig = analysis_.exprs.at(&e.args[0]).type.fn_sig.get();
                arg_offset = 1;
            } else if (meta.ref_field_call) {
                const Index recv_slot = lower_method_receiver(e, scope, true);
                if (!live_) return none;
                const auto& st = *effective_receiver_type(e).structure;
                const detail::Type& fty = st.fields[meta.field_index];
                fp_sig = fty.fn_sig.get();
                fn_slot = slot(types_.lower(fty, e.pos));
                fn_.code[append(Op::Field, e.pos, fn_slot, {recv_slot})].target = meta.field_index;
                arg_offset = 1;
            } else {
                const Index local = *scope.find(e.text);
                fn_slot = slot(fn_.slots.at(local));
                copy(fn_slot, local, e.pos);
            }
            std::vector<Index> call_args{fn_slot};
            for (std::size_t n = arg_offset; n < e.args.size(); ++n) {
                const bool arg_borrow = fp_sig && (n - arg_offset) < fp_sig->params.size()
                    ? fp_sig->params[n - arg_offset].is_borrowed_value()
                    : analysis_.exprs.at(&e.args[n]).type.is_borrowed_value();
                call_args.push_back(expression(e.args[n], scope, arg_borrow));
                if (!live_) return none;
            }
            const Index dst = slot(type, meta.type.is_borrowed_value());
            append(Op::CallIndirect, e.pos, dst, std::move(call_args));
            return dst;
        }
        const Index hidden = meta.closure ? meta.closure->captures.size() : 0;
        // 명령에 담는 순서는 매개변수 슬롯 순서다. 인자 식은 그와 별개로 소스 순서로
        // 낮추고, 탈출한 식 뒤에 있는 인자나 호출 명령을 만들지 않는다.
        args.resize(hidden + e.args.size() + meta.default_arguments.size());
        const bool projection = e.kind == K::Field || e.kind == K::Index;
        const bool borrowed_method = e.kind == K::Method &&
            meta.method != detail::Method::PhiReveal &&
            meta.method != detail::Method::MutexIntoInner &&
            meta.method != detail::Method::RwLockIntoInner &&
            (!meta.callee || !meta.callee->has_receiver() || meta.callee->borrowed_receiver());
        for (Index n = 0; n < e.args.size(); ++n) {
            if (meta.builtin == B::DurationFromSeconds && meta.argument_slot(n) == 1) continue;
            const bool receiver = n == 0 && (projection || borrowed_method);
            const bool borrowed = (n < meta.borrowed_args.size() && meta.borrowed_args[n]) ||
                (n == 1 && (meta.method == detail::Method::SecretCtEq ||
                            meta.method == detail::Method::PatientIdMatches));
            const Expr& arg_e = e.args[n];
            const bool call_raw_ptr_ref = e.kind == K::Call &&
                (meta.builtin == B::PtrFromRef || meta.builtin == B::PtrFromMut);
            Index value = none;
            if (n == 0 && (projection || e.kind == K::Method) &&
                (meta.box_deref_depth > 0 ||
                 (receiver && arg_e.kind == K::Unary && arg_e.text == "*" && !arg_e.args.empty() &&
                  !analysis_.exprs.at(&arg_e.args.front()).type.is_ref() &&
                  engine_detail::is_box(analysis_.exprs.at(&arg_e.args.front()).type)))) {
                value = lower_method_receiver(e, scope, receiver || borrowed);
                if (!live_) return none;
            } else {
                const bool unwrap_deref = receiver && arg_e.kind == K::Unary && arg_e.text == "*" &&
                    (analysis_.exprs.at(&arg_e.args.front()).type.referent().kind == detail::Kind::Struct ||
                     (e.kind == K::Index &&
                      analysis_.exprs.at(&arg_e.args.front()).type.referent().kind == detail::Kind::Array));
                value = unwrap_deref
                    ? expression(arg_e.args.front(), scope, true)
                    : expression(arg_e, scope, receiver || borrowed || call_raw_ptr_ref);
                if (!live_) return none;
            }
            if (n == 0 && meta.arc_receiver) {
                const detail::Type* inside = &effective_receiver_type(e);
                while (inside->kind == detail::Kind::Struct && inside->structure->is_arc()) {
                    const Index box = slot(fn_.slots.at(value), true);
                    append(Op::ArcBorrow, e.pos, box, {value});
                    inside = &inside->structure->fields.front().referent();
                    value = slot(types_.lower(*inside, e.pos), true);
                    fn_.code[append(Op::Field, e.pos, value, {box})].target = 0;
                }
            }
            args[hidden + meta.argument_slot(n)] = value;
        }
        for (const auto& [slot, value] : meta.default_arguments) {
            args[hidden + slot] = default_argument(*value, meta.predicate_call);
            if (!live_) return none;
        }
        if (hidden != 0) {
            const bool consume = meta.closure->access == CaptureAccess::Consume;
            const bool boxed = consume || analysis_.passed_callbacks.contains(meta.closure);
            Index environment = boxed ? *scope.find(e.text) : none;
            if (consume) {
                const Index moved = slot(fn_.slots.at(environment));
                append(Op::Bind, e.pos, moved, {environment});
                environment = moved;
            }
            const auto* storage = boxed ? nullptr : &closure_slots_.at(meta.closure);
            const auto& signatures = analysis_.signatures.at(meta.callee).params;
            for (Index i = 0; i < hidden; ++i) {
                if (signatures[i].is_cell_ref()) {
                    const Index address = slot(Type::CellRef);
                    fn_.code[append(Op::CellAddress, e.pos, address, {boxed ? environment : (*storage)[i]})].target = boxed ? i : none;
                    args[i] = address;
                } else if (boxed) {
                    const Type parameter = types_.lower(signatures[i], e.pos);
                    const bool take = consume && types_.owns(parameter) && !signatures[i].is_borrowed_value();
                    const Index value = slot(parameter, !take);
                    fn_.code[append(take ? Op::TakeField : Op::Field, e.pos, value, {environment})].target = i;
                    args[i] = value;
                } else {
                    args[i] = (*storage)[i];
                }
            }
        }
        if (meta.discarded_async_call) return none;
        Op op;
        if (e.kind == K::Format) {
            // 계산된 것을 포함해 단일 텍스트 부분은 이미 올바른 값을 가진다.
            if (args.size() == 1 && fn_.slots.at(args.front()) == Type::Text) return args.front();
            op = args.empty() ? Op::String : Op::Format;
        } else if (e.kind == K::Field) {
            op = types_.owns(type) && !borrow ? Op::TakeField : Op::Field;
        } else if (e.kind == K::Array) {
            op = Op::MakeArray;
        } else if (e.kind == K::Range) {
            op = Op::MakeRange;
        } else if (e.kind == K::Repeat) {
            op = Op::RepeatArray;
        } else if (e.kind == K::Index) {
            const auto& sequence = effective_receiver_type(e);
            op = sequence.kind == detail::Kind::Slice ? Op::SliceIndex
                : (sequence.kind == detail::Kind::Struct && sequence.structure->is_vector() ? Op::VecIndex : Op::IndexArray);
        } else if (e.kind == K::Binary &&
                   analysis_.exprs.at(&e.args.front()).type.kind == detail::Kind::Affine) {
            // `transform * point`이며, 정적 왼쪽 피연산자 타입으로 선택된다. 두
            // 피연산자는 이미 왼쪽에서 오른쪽으로 평가되었다.
            op = Op::ApplyAffine;
        } else if (e.kind == K::Unary || e.kind == K::Binary) {
            op = e.kind == K::Unary ? Op::Unary : Op::Binary;
        } else if (e.kind == K::Cast) {
            if (meta.i32_scale != 1) {
                op = Op::ScaleI32;
            } else if (meta.i64_scale != 1) {
                op = Op::ScaleI64;
            } else if (fn_.slots.at(args.front()) == type) {
                if (type != Type::F64) return args.front();
                op = Op::Scale; // 따로 반올림되는 곱셈을 한 뒤 아핀 오프셋을 더한다.
            } else {
                const Type source = fn_.slots.at(args.front());
                op = type == Type::F32 || type == Type::F64 ? Op::ToFloat :
                    is_signed_integer(source) ? Op::WidenSigned : Op::WidenUnsigned;
            }
        } else if (e.kind == K::Method && !meta.callee) {
            switch (meta.method) {
            case detail::Method::Clone: return args.front();
            case detail::Method::PhiMap:
            case detail::Method::OptionMap:
            case detail::Method::OptionIsSome:
            case detail::Method::OptionIsNone:
            case detail::Method::OptionUnwrapOr:
            case detail::Method::OptionAndThen:
            case detail::Method::ResultMap:
            case detail::Method::ResultMapOr:
            case detail::Method::ResultIsOk:
            case detail::Method::ResultIsErr:
            case detail::Method::ResultUnwrapOr:
            case detail::Method::ResultAndThen:
            case detail::Method::ResultMapErr:
            case detail::Method::VecMap:
            case detail::Method::VecFilter:
            case detail::Method::VecClone:
            case detail::Method::OptionClone:
            case detail::Method::PhiClone:
            case detail::Method::VecIsEmpty:
            case detail::Method::VecPop:
            case detail::Method::VecClear:
            case detail::Method::VecFold:
            case detail::Method::VecAny:
            case detail::Method::VecAll:
            case detail::Method::SliceLen:
            case detail::Method::SliceIsEmpty:
            case detail::Method::SliceGet:
            case detail::Method::SliceFirst:
            case detail::Method::SliceLast:
            case detail::Method::CheckedConvert:
            case detail::Method::RoundConvert: return none; // Handled before operand lowering.
            case detail::Method::PhiReveal: {
                fn_.code[append(Op::Audit, e.pos, slot(Type::Unit), {args.at(1)})].text = "phi_reveal";
                if (fn_.slots.at(args.front()) == Type::Phi) {
                    const Index out = slot(Type::Text);
                    append(Op::Reveal, e.pos, out, {args.front()});
                    return out;
                }
                return args.front();
            }
            case detail::Method::ArcClone: op = Op::ArcClone; break;
            case detail::Method::Into: {
                const Type source = fn_.slots.at(args.front());
                if (source == type) return args.front();
                op = is_signed_integer(source) ? Op::WidenSigned : Op::WidenUnsigned;
                break;
            }
            case detail::Method::ChannelSend: op = Op::Send; break;
            case detail::Method::ChannelRecv: op = Op::Receive; break;
            case detail::Method::NextJob: op = Op::NextJob; break;
            case detail::Method::AtomicLoad: op = Op::AtomicLoad; break;
            case detail::Method::AtomicStore: op = Op::AtomicStore; break;
            case detail::Method::Distance: op = Op::Distance; break;
            case detail::Method::FloatMin: op = Op::FloatMin; break;
            case detail::Method::FloatMax: op = Op::FloatMax; break;
            case detail::Method::FloatIsNan: op = Op::FloatIsNan; break;
            case detail::Method::FloatIsFinite: op = Op::FloatIsFinite; break;
            case detail::Method::Len:
                op = Op::Integer; // 수신자와 그 효과는 이미 평가되었다.
                args.clear();
                break;
            case detail::Method::VecLen: op = Op::VecLen; break;
            case detail::Method::VecPush: op = Op::VecPush; break;
            case detail::Method::VecRemove: op = Op::VecRemove; break;
            case detail::Method::VecSwapRemove: op = Op::VecSwapRemove; break;
            case detail::Method::MutexLock: op = Op::MutexLock; break;
            case detail::Method::MutexTryLock: op = Op::MutexTryLock; break;
            case detail::Method::MutexIsPoisoned: op = Op::MutexIsPoisoned; break;
            case detail::Method::MutexClearPoison: op = Op::MutexClearPoison; break;
            case detail::Method::MutexIntoInner: op = Op::MutexIntoInner; break;
            case detail::Method::RwLockRead: op = Op::RwLockRead; break;
            case detail::Method::RwLockTryRead: op = Op::RwLockTryRead; break;
            case detail::Method::RwLockWrite: op = Op::RwLockWrite; break;
            case detail::Method::RwLockTryWrite: op = Op::RwLockTryWrite; break;
            case detail::Method::RwLockIsPoisoned: op = Op::RwLockIsPoisoned; break;
            case detail::Method::RwLockClearPoison: op = Op::RwLockClearPoison; break;
            case detail::Method::RwLockIntoInner: op = Op::RwLockIntoInner; break;
            case detail::Method::GuardGet: op = Op::GuardGet; break;
            case detail::Method::GuardSet: op = Op::GuardSet; break;
            case detail::Method::GuardReplace: op = Op::GuardReplace; break;
            case detail::Method::PtrIsNull: op = Op::RawPtrIsNull; break;
            case detail::Method::PtrCast: return args.front();
            case detail::Method::SecretCtEq: op = Op::SecretCtEq; break;
            case detail::Method::SecretByteLen: op = Op::SecretByteLen; break;
            case detail::Method::SecretTryMlock: op = Op::SecretTryMlock; break;
            case detail::Method::PatientIdMatches: op = Op::PatientIdEq; break;
            case detail::Method::PatientIdIsEmpty: op = Op::PatientIdIsEmpty; break;
            case detail::Method::CodeAsStr: return args.front();
            default: unsupported(e.pos, "this method");
            }
        } else {
            switch (meta.builtin) {
            case B::DurationFromSeconds:
                args.resize(1); // 나머지 슬롯은 검사한 반올림 표기다.
                op = Op::DurationFromSeconds;
                break;
            case B::VecNew: op = Op::MakeStruct; break;
            case B::BoxNew: op = Op::MakeStruct; break;
            case B::SecretNew: op = Op::SecretNew; break;
            case B::PatientIdNew: op = Op::PatientIdNew; break;
            case B::PtrFromRef:
            case B::PtrFromMut: op = Op::RawPtrFromRef; break;
            case B::PtrNull:
            case B::PtrNullMut: op = Op::RawPtrNull; break;
            case B::SliceFromRawParts:
            case B::SliceFromRawPartsMut: op = Op::SliceFromRawParts; break;
            case B::MutexNew: op = Op::MutexNew; break;
            case B::RwLockNew: op = Op::RwLockNew; break;
            case B::ArcNew: {
                const Index box = slot(type);
                append(Op::MakeStruct, e.pos, box, std::move(args));
                const Index handle = slot(type);
                append(Op::ArcWrap, e.pos, handle, {box});
                return handle;
            }
            case B::Println: case B::LogInfo: op = Op::Print; break;
            case B::TraceAudit: op = Op::Audit; break;
            case B::DevBreakpointIf: op = Op::DevBreakpointIf; break;
            case B::DevTrace: op = Op::DevTrace; break;
            case B::Assert: op = Op::Guard; break;
            case B::ChannelBounded: op = Op::ChannelNew; break;
            case B::PhiNew:
                if (meta.type.element) return args.front();
                op = Op::Protect;
                break;
            case B::SleepUntil: op = Op::SleepUntil; break;
            case B::ClockNow: op = Op::ClockNow; break;
            case B::AtomicNew: op = Op::AtomicNew; break;
            case B::CellNew: unsupported(e.pos, "unexpected Cell constructor lowering");
            case B::PointNew: op = Op::MakePoint; break;
            case B::AffineFlip: op = Op::AffineFlip; break;
            case B::LiveIo: op = Op::LiveIo; break;
            case B::LiveDrop: op = Op::Drop; break;
            case B::ReadLine: op = Op::ReadLine; break;
            case B::TextField: op = Op::TextField; break;
            case B::TextFieldCount: op = Op::TextFieldCount; break;
            case B::TextByteLen: op = Op::TextByteLen; break;
            case B::TextContainsOnly: op = Op::TextContainsOnly; break;
            case B::TextTrim: op = Op::TextTrim; break;
            case B::TextContains: op = Op::TextContains; break;
            case B::TextStartsWith: op = Op::TextStartsWith; break;
            case B::TextEndsWith: op = Op::TextEndsWith; break;
            case B::TextReplace: op = Op::TextReplace; break;
            case B::TextByteAt: op = Op::TextByteAt; break;
            case B::TextSlice: op = Op::TextSlice; break;
            case B::TextIndexOf: op = Op::TextIndexOf; break;
            case B::TextParseI32Ok: op = Op::TextParseIntOk; break;
            case B::TextParseI32: op = Op::TextParseIntValue; break;
            case B::TextParseI64Ok: op = Op::TextParseIntOk; break;
            case B::TextParseI64: op = Op::TextParseIntValue; break;
            case B::FromAbsolute:
                // 검사된 비율 수량은 이미 한 번 평가되었다.
                // 정확한 변환은 캐스트가 사용하는 것과 같은 Scale이다.
                if (fn_.slots.at(args.front()) != Type::F64 || type != Type::F64) {
                    throw std::logic_error("checked from_absolute operand must be f64");
                }
                if (meta.number == 1.0 && meta.offset == 0.0) return args.front();
                op = Op::Scale;
                break;
            case B::None:
                op = !meta.extern_callee.empty() ? Op::ExternCall : Op::Call;
                break;
            default: unsupported(e.pos, "this built-in function");
            }
        }
        const Index dst = slot(type, op == Op::Field || op == Op::IndexArray || op == Op::VecIndex ||
                                         op == Op::SliceIndex || meta.type.is_borrowed_value());
        Instruction& i = fn_.code[append(op, e.pos, dst, std::move(args))];
        if (op == Op::LiveIo) i.integer = static_cast<std::int32_t>(meta.live_op);
        if (op == Op::SecretNew) i.integer = analysis_.exprs.at(&e.args.front()).type.owned_text ? 1 : 0;
        if (meta.builtin == B::TextParseI32Ok || meta.builtin == B::TextParseI32) i.integer = 3;
        if (meta.builtin == B::TextParseI64Ok || meta.builtin == B::TextParseI64) i.integer = 4;
        if (op == Op::Unary || op == Op::Binary) i.text = e.text;
        if (op == Op::MakeRange) i.integer = is_inclusive_range(e.text);
        if (op == Op::ExternCall) {
            const Index id = types_.extern_id(meta.extern_callee);
            if (id == none) unsupported(e.pos, "unknown extern \"C\" function");
            i.target = id;
        }
        if (op == Op::Call) {
            remember_call_requirements(fn_, e, meta);
            i.target = ids_.at(meta.callee);
            i.predicate_call = meta.predicate_call || default_predicate_;
            // 셀로 복제된 기본식은 검사한 모듈 판의 특수화로 디스패치한다.
            i.local_closure_call = meta.closure != nullptr ||
                (meta.callee->local && !(repl_root_ && meta.method_template));
            i.direct_repl_call = repl_root_ && repl_root_->kind == Statement::Kind::Tail &&
                                 &e == &repl_root_->values.front();
        }
        if (op == Op::Field || op == Op::TakeField) i.target = meta.field_index;
        if (op == Op::Guard) i.text = "assert";
        if (op == Op::Scale) {
            i.number = meta.number;
            i.offset = meta.offset;
        }
        if (op == Op::ScaleI32) i.integer = meta.i32_scale;
        if (op == Op::ScaleI64) i.i64_scale = meta.i64_scale;
        if (op == Op::Integer) i.integer = effective_receiver_type(e).length;
        if (op == Op::Print) i.text = display_unit(e.args.front());
        if (op == Op::Format) {
            for (const Expr& part : e.args) i.format_units.push_back(display_unit(part));
        }
        if (op == Op::Guard && meta.type.kind == detail::Kind::Never) {
            append(Op::Unreachable, e.pos); // 정적으로 거짓인 단언은 항상 패닉한다.
            live_ = false;
        }
        if (op == Op::Send || op == Op::Receive || op == Op::NextJob || op == Op::SleepUntil ||
            (op == Op::Call && meta.callee->is_async))
            check(e.pos);
        return dst;
    }

    const detail::Analysis& analysis_;
    const FunctionIds& ids_;
    Types& types_;
    Function& fn_;
    std::vector<Index> active_; // 현재 어휘 스코프의 소유 지역 변수와 임시 값이다.
    LoopTargets* loop_ = nullptr;
    std::unordered_map<const detail::ClosureInfo*, std::vector<Index>> closure_slots_;
    bool live_ = true;
    bool default_predicate_ = false;
    bool has_post_ = false;
    Index result_ = none;
    std::vector<Index> exits_;
    bool cancellable_; // 타임아웃을 사용하는 프로그램에서 도달 가능한 async 함수다.
    std::vector<Index> escape_;         // 함수를 떠나는 취소 검사다.
    std::vector<Index>* handler_ = &escape_; // 가장 안쪽 둘러싼 스코프의 검사다.
    bool debug_;              // 디버그 세션을 위한 지점과 바인딩을 생성한다.
    const Statement* repl_root_;
    std::vector<Index>* repl_binding_outputs_;
    Index visible_ = none;    // 가장 안쪽의 보이는 바인딩이다(디버그 낮추기 전용).
};

} // namespace

void collect_param_ranges(const detail::Signature& sig, Function& fn) {
    const Index count = std::min<Index>(fn.parameters, sig.params.size());
    for (Index i = 0; i < count; ++i) {
        const auto& param = sig.params[i];
        if (param.is_borrowed_value() ||
            param.kind != detail::Kind::RangeValue || !param.structure || !param.structure->bounded_range()) {
            continue;
        }
        const auto& br = *param.structure->bounded_range();
        if (const auto* ib = std::get_if<detail::RangeBounds<std::int64_t>>(&br.bounds)) {
            int bits = 0;
            bool is_signed = true;
            switch (br.base.kind) {
            case detail::Kind::UInt8: bits = 8; is_signed = false; break;
            case detail::Kind::UInt16: bits = 16; is_signed = false; break;
            case detail::Kind::UInt32: bits = 32; is_signed = false; break;
            case detail::Kind::UInt64: bits = 64; is_signed = false; break;
            case detail::Kind::Int8: bits = 8; is_signed = true; break;
            case detail::Kind::Int16: bits = 16; is_signed = true; break;
            case detail::Kind::Int64: bits = 64; is_signed = true; break;
            case detail::Kind::Int32: bits = 32; is_signed = true; break;
            default: break;
            }
            if (bits != 0) {
                fn.param_ranges.push_back(IntRangeHint{i, ib->lower, ib->upper, ib->inclusive, is_signed, bits});
            }
        }
    }
}

Module lower(const salus::Program& program, bool debug, std::optional<char> safety_class) {
    return lower(program, detail::analyze(program, true, nullptr, nullptr, nullptr, safety_class),
                 debug, false, safety_class);
}

// 호출 명령과 소멸자에서 쓸 함수 인덱스를 먼저 정한다. 개별 본문을 변환할 때 아직 변환되지 않은 함수도 가리킬 수 있다.
Module lower(const salus::Program& program, const detail::Analysis& analysis, bool debug, bool retain_destructors,
             std::optional<char> safety_class) {
    Module module;
    FunctionIds ids;
    std::vector<const salus::Function*> declarations;
    for (const auto& f : program.functions) {
        if (f.type_parameter) continue;
        ids.emplace(&f, declarations.size());
        declarations.push_back(&f);
    }
    // 동명 선언도 서로 다른 함수 인덱스를 받는다. 호출은 검사에서 해석한 AST 선언을
    // 사용하므로 지역 함수의 이름을 모듈 수준의 리로드 대상에 등록할 필요가 없다.
    for (const auto* fn : analysis.local_functions) {
        ids.emplace(fn, declarations.size());
        declarations.push_back(fn);
    }
    for (const auto& closure : analysis.closures) {
        ids.emplace(&closure->body, declarations.size());
        declarations.push_back(&closure->body);
    }
    // 살아 있는 객체는 편집된 소스에서 그 타입의 마지막 생성보다 오래 남을 수 있다.
    if (debug || retain_destructors) {
        for (const auto& structure : program.structures) {
            if (!structure.destructor || structure.type_parameter) continue;
            ids.emplace(&*structure.destructor, declarations.size());
            declarations.push_back(&*structure.destructor);
        }
    }
    Types types(module, ids, declarations);
    for (const auto& [name, sig] : analysis.extern_functions) {
        Module::ExternDecl decl;
        decl.name = name;
        for (const auto& p : sig.params) {
            decl.params.push_back(types.lower(p, Position{}));
            decl.param_borrowed.push_back(p.is_borrowed_value());
            decl.param_exclusive.push_back(p.is_exclusive_borrow());
        }
        decl.result = types.lower(sig.result, Position{});
        module.externs.push_back(std::move(decl));
    }
    module.live_io = analysis.live_io;
    module.effectful_functions = analysis.effectful_functions;
    if (debug && module.live_io)
        throw Diagnostic{analysis.main ? analysis.main->pos : Position{}, "E_RUNTIME",
                         "binary I/O is unavailable in debugging (salus debug runs pure Salus under MIR replay; "
                         "use runMode: \"native\" with noDebug: true, `salus run --engine native`, or `salus build` "
                         "for live I/O and C FFI)"};
    bool timed = false;
    for (const auto& [expr, info] : analysis.exprs) {
        if (info.parameter_default) continue;
        if (expr->kind == Expr::Kind::Timeout) timed = true;
        if (info.builtin == detail::Builtin::ClockNow) module.tasks = true; // 동기 진입점에서도 유효하다.
    }
    module.entry = analysis.main ? ids.at(analysis.main) : none;
    module.result_main = analysis.main && detail::is_main_result(analysis.signatures.at(analysis.main).result);
    // 명목 타입을 낮추면 필드를 통해 도달하는 것을 포함해 그 소멸자가 대기열에 들어간다.
    // 사용되지 않는 struct 선언에는 생성 코드가 필요 없다.
    for (Index n = 0; n < declarations.size(); ++n) {
        const auto& f = *declarations[n];
        if (f.is_async) module.tasks = true;
        const auto& sig = analysis.signatures.at(&f);
        if (!f.local && analysis.inferred_results.contains(&f))
            module.inferred_results.emplace(std::pair{f.pos.file, f.name}, detail::type_identity(sig.result));
        if (!f.local)
            for (const auto& loan : sig.returned_text)
                module.returned_text[{f.pos.file, f.name}].insert(loan.index);
        Function fn{f.name, f.pos, types.lower(sig.result, f.result.pos), f.params.size(), {}, {}, {}, none, {}, {}};
        const std::optional<char> mod_cls =
            f.pos.file < program.modules.size() ? program.modules[f.pos.file].safety_class : program.safety_class;
        fn.is_test_only = f.is_test || f.is_test_only;
        fn.class_c_no_alloc = (stricter_safety_class(mod_cls, safety_class) == 'C' && !f.is_init && !f.is_test &&
                               !f.is_test_only);
        fn.block_local = f.local;
        fn.method_specialization = f.type_parameter.has_value();
        fn.result_borrowed = uses_borrowed_struct_mir(sig.result);
        fn.is_async = f.is_async;
        fn.phi_map_body = std::ranges::any_of(analysis.closures, [&](const auto& c) {
            return c->is_phi_map && &c->body == &f;
        });
        collect_param_ranges(sig, fn);
        for (Index i = 0; i < f.params.size(); ++i) {
            const Type type = types.lower(sig.params[i], f.params[i].type.pos);
            fn.slots.push_back(type);
            if (types.owns(type) && !f.name.starts_with('~') && !sig.params[i].is_borrowed_value() &&
                !f.params[i].type.is_live_handle_borrow())
                fn.owners.push_back(i);
        }
        Lowerer(analysis, ids, types, fn, timed && f.is_async, debug).body(f);
        if (!module.tasks)
            module.tasks = std::ranges::any_of(fn.code, [](const Instruction& inst) { return inst.op == Op::ClockNow; });
        module.functions.push_back(std::move(fn));
    }
    inherit_local_requirements(module);
    verify_or_throw(module, false);
    return module;
}

static const salus::Expr* first_function_expr(const salus::Function& fn) {
    if (!fn.contracts.empty()) return &fn.contracts.front().predicate;
    for (const auto& st : fn.body) {
        if (!st.values.empty()) return &st.values.front();
        if (st.function) {
            if (const auto* found = first_function_expr(*st.function)) return found;
        }
    }
    return nullptr;
}

static bool has_analyzed_body(const salus::Function& fn, const detail::Analysis& analysis) {
    const salus::Expr* expr = first_function_expr(fn);
    return !expr || analysis.exprs.contains(expr);
}

Module lower_repl_cell(const salus::Function& cell, const detail::Analysis& analysis) {
    Module module;
    FunctionIds ids{{&cell, 0}};
    std::vector<const salus::Function*> declarations{&cell};
    for (const auto& [name, fn] : analysis.functions) {
        if (fn->type_parameter) continue;
        ids.emplace(fn, declarations.size());
        declarations.push_back(fn);
    }
    for (const auto& instance : analysis.method_instances) {
        ids.emplace(&instance->body, declarations.size());
        declarations.push_back(&instance->body);
    }
    for (const auto* fn : analysis.local_functions) {
        if (ids.try_emplace(fn, declarations.size()).second) declarations.push_back(fn);
    }
    for (const auto& closure : analysis.closures) {
        if (ids.try_emplace(&closure->body, declarations.size()).second) declarations.push_back(&closure->body);
    }
    Types types(module, ids, declarations);
    for (Index index = 0; index < declarations.size(); ++index) {
        const auto* decl = declarations[index]; // 명목 타입을 낮추는 과정에서 소멸자가 추가될 수 있다.
        const auto& signature = analysis.signatures.at(decl);
        Function fn{decl->name, decl->pos, types.lower(signature.result, decl->result.pos),
                    signature.params.size(), {}, {}, {}, none, {}, {}};
        fn.block_local = decl->local;
        fn.method_specialization = decl->type_parameter.has_value();
        fn.result_borrowed = uses_borrowed_struct_mir(signature.result);
        fn.is_async = decl->is_async;
        for (Index i = 0; i < fn.parameters; ++i) {
            const Type type = types.lower(signature.params[i], decl->params[i].type.pos);
            fn.slots.push_back(type);
            if (decl != &cell && types.owns(type) && !decl->name.starts_with('~') &&
                !signature.params[i].is_borrowed_value() && !decl->params[i].type.is_live_handle_borrow())
                fn.owners.push_back(i);
        }
        // 가져온 함수 본문은 현재 실행 중인 판에 남는다. 셀은 해당 함수의 서명만 사용한다.
        // 셀에서 새로 특수화된 소멸자·지역 함수는 셀 본문과 함께 낮춘다.
        if (decl == &cell) {
            for (Index i = 0; i < fn.parameters; ++i) module.repl_binding_outputs.push_back(i);
            Lowerer(analysis, ids, types, fn, false, false, &cell.body.front(), &module.repl_binding_outputs).body(cell);
        } else if (decl->local && has_analyzed_body(*decl, analysis)) {
            Lowerer(analysis, ids, types, fn, false, false).body(*decl);
        }
        if (!module.tasks)
            module.tasks = std::ranges::any_of(fn.code, [](const Instruction& inst) { return inst.op == Op::ClockNow; });
        module.functions.push_back(std::move(fn));
    }
    inherit_local_requirements(module);
    for (const Expr* expr : detail::cell_expressions(cell.body.front(), analysis))
        if (expr->kind == Expr::Kind::Timeout || analysis.exprs.at(expr).builtin == detail::Builtin::ClockNow) module.tasks = true;
    verify_or_throw(module, true);
    return module;
}

} // namespace salus::mir
