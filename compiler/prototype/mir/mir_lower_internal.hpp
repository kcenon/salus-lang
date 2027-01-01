#pragma once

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

namespace salus::mir::lower_detail {

bool uses_borrowed_struct_mir(const detail::Type& ref_ty);
[[noreturn]] void unsupported(Position pos, const std::string& what);
std::string unit_suffix(const detail::Type& raw);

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

void remember_call_requirements(Function& caller, const Expr& expression, const detail::ExprInfo& checked);
void inherit_local_requirements(Module& module);

class Lowerer {
public:
    Lowerer(const detail::Analysis& analysis, const FunctionIds& ids, Types& types, Function& fn,
            bool cancellable, bool debug, const Statement* repl_root = nullptr,
            std::vector<Index>* repl_binding_outputs = nullptr,
            bool persist_repl_bindings = false)
        : analysis_(analysis), ids_(ids), types_(types), fn_(fn), cancellable_(cancellable), debug_(debug),
          repl_root_(repl_root), repl_binding_outputs_(repl_binding_outputs),
          persist_repl_bindings_(persist_repl_bindings) {}

    // 본문에서 아직 대상을 모르는 취소 분기를 모아 함수의 정리 경로에 연결한다. 소유 값과 반환 예정 값도 이 경로에서 정리한다.
    void body(const salus::Function& decl);
    void body_repl_cell(const Statement& cell, const std::vector<Parameter>& params,
                        const detail::Signature& signature, Position pos);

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
    void site(Position pos);

    // 바인딩을 그 어휘 스코프의 이후 지점에서 보이게 한다.
    void bind(const std::string& name, Index slot, const detail::Type& type);

    void lower_body(const salus::Function& decl);

    // 일시 중단될 수 있는 연산 뒤에는 현재 취소 처리기로 떠난다.
    // async 함수만 프레임 밖으로 전파한다.
    // 취소 여부를 확인하는 명령을 현재 핸들러 목록에 넣어 둔다. 정리 코드의 주소가 정해진 뒤 분기 대상을 채운다.
    void check(Position pos);

    Index task_scope(const Expr& e, Scope& scope);

    static std::vector<Index> operand(Index value);

    Index slot(Type t, bool borrowed = false);

    Index place_ref_slot(Type t);

    Index append(Op op, Position pos, Index dst = none, std::vector<Index> args = {});

    void copy(Index dst, Index src, Position pos);

    void guard(const Contract& clause, Scope& scope, const char* kind);

    void drop_from(Index mark, Position pos);

    void close(Index mark, Position pos);

    struct LoopTargets {
        Index mark, head;
        std::vector<Index> exits;
        Index result = none; // `loop`의 값 슬롯이다. 반복의 정리 영역보다 먼저 만들어 break 뒤에도 산다.
    };

    Index loop_jump(const Expr& e, Scope& scope);

    // 같은 소스 위치와 바인딩 집합의 정지 지점이 바로 앞에 있으면 재사용한다. 반복할 때 중단점이 중복 발동하지 않게 한다.
    Index loop_site(Position pos);

    struct BoundedLoopSlots {
        Index counter;
        Index limit;
        Index one;
    };

    std::optional<BoundedLoopSlots> init_bounded_loop(const Expr& e);

    void step_bounded_loop(const Expr& e, const std::optional<BoundedLoopSlots>& slots);

    Index while_loop(const Expr& e, Scope& scope);

    // `loop`은 조건 분기가 없다. break 간선만 다음 명령으로 이어지며, 값 있는 break는 결과 슬롯을 채운다.
    Index loop_expression(const Expr& e, Scope& scope, Type type, bool borrowed_result = false);

    Index for_await_loop(const Expr& e, Scope& scope);

    Index for_loop(const Expr& e, Scope& scope);

    const detail::Type& effective_receiver_type(const Expr& call_expr) const;

    Index lower_method_receiver(const Expr& call_expr, Scope& scope, bool borrow);

    Index vector_retain(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index phi_map(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index option_map(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index result_map(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index result_map_or(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index vector_map(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    static bool is_owned_detail(const detail::Type& type);

    Index emit_clone_value(Index src_slot, const detail::Type& raw_type, Position pos);

    Index cloned_receiver(const Expr& e, Scope& scope);

    Index vector_filter(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index variant_tag_check(const Expr& e, Scope& scope, bool expect_zero);

    Index variant_unwrap_or(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index option_and_then(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index result_and_then(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index result_map_err(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index vector_is_empty(const Expr& e, Scope& scope);

    Index vector_pop(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index slice_len(const Expr& e, Scope& scope);

    Index slice_is_empty(const Expr& e, Scope& scope);

    Index slice_get(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index slice_first_or_last(const Expr& e, Scope& scope, const detail::ExprInfo& info, bool first);

    Index lower_slice_borrow(const Expr& e, Scope& scope, const detail::ExprInfo& meta);

    Index vector_clear(const Expr& e, Scope& scope);

    Index vector_fold(const Expr& e, Scope& scope, const detail::ExprInfo& info);

    Index vector_quantifier(const Expr& e, Scope& scope, const detail::ExprInfo& info, bool is_any);

    void finish_return(Position pos, Index value);

    void exit(Index value, Position pos);

    Index statements(
        const std::vector<Statement>& stmts, Scope& scope, Type type, Position pos,
        bool borrowed_result = false);

    // 살아 있는 각 분기에서 나온 값을 공통 결과 슬롯에 복사한다. 반환 등으로 이미 빠져나간 분기에서는 값을 읽지 않는다.
    Index branch(const Expr& e, Scope& scope, Type type, bool borrowed_result = false);

    // 호출자가 비교의 성공 간선과 실패 간선을 패치한다.
    Index compare_branch(Index subject, Index literal, Position pos, const char* op);

    Index pattern_branch(Index subject, const Pattern& p, std::int32_t bound, const char* op);

    void patch_misses(std::vector<Index>& branches);

    bool nested_pattern(const Pattern& pattern) const;

    Index borrowed_payload(Index subject, detail::PatternStep step, Position pos);

    Index test_scalar(Index subject, const Pattern& p, std::vector<Index>& misses);

    void test_variant(Index subject, Index tag, const Pattern& p, std::vector<Index>& misses);

    // 성공한 대안은 공유되는 하나의 guard/본문으로 점프한다. 실패한
    // 비교는 다음 대안이나 다음 arm으로 흘러내린다.
    void match_patterns(Index value, Index subject, const std::vector<Pattern>& patterns, std::vector<Index>& misses);

    // 데이터를 담은 열거형은 활성 변형 태그를 먼저 읽는다. 정수·불리언 등은 원래 값을 바로 패턴과 비교한다.
    Index pattern_tag(const Expr& init, Index subject);

    Index pattern_tag(const detail::Type& raw_t, Index subject, Position pos);

    std::vector<Index> binding_slots(const Pattern& p, bool guard = false, Index subject = none);

    void publish_bindings(const Pattern& first, const std::vector<Index>& slots, Scope& scope);

    void project(const std::vector<Pattern>& patterns, const std::vector<Index>& slots, Index subject, Index tag, bool guard);

    void pattern_let(const Statement& st, Scope& scope);

    Index match(const Expr& e, Scope& scope, Type type, bool borrowed_result = false);

    Index logical(const Expr& e, Scope& scope);

    // 표시되는 값의 정적 표시 접미사: 수량이면 그 단위, 아니면 빈 값이다.
    std::string display_unit(const Expr& shown_expr) const;

    Index integer(Type type, std::int64_t value, Position pos);

    Index make_variant(Type type, std::int32_t tag, std::vector<Index> payload, Position pos);

    Index float32(float value, Position pos);

    Index code_parse(const Expr& e, Scope& scope, Type type, std::int32_t system);

    Index integer_unit_convert(const Expr& e, Scope& scope, Type type, const detail::ExprInfo& meta);

    Index checked_div(const Expr& e, Scope& scope, Type type);

    Index bounded_range_from_str(const Expr& e, Scope& scope, Type type, const detail::BoundedRange& range);

    Index checked_range(const Expr& e, Scope& scope, Type type, const detail::BoundedRange* range);

    Index propagate(const Expr& e, Scope& scope, Type type);

    Index unwrap_result(const Expr& operand, Index value, Type type, Position pos);

    Index take_first_payload(Index value, Type type, Position pos);

    Index coalesce(const Expr& e, Scope& scope, Type type);

    Index optional_chain(const Expr& e, Scope& scope, Type type);

    void emit_value_equal(const detail::Type& raw_type, Index a, Index b, Index result, Position pos, bool equal_op);

    Index value_comparison(const Expr& e, Scope& scope);

    Index default_argument(const salus::Function& value, bool predicate);

    Index await_future(const Expr& e, Scope& scope, Type result, const detail::ClosureInfo& closure);

    Index expression(const Expr& e, Scope& scope, bool borrow = false);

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
    bool persist_repl_bindings_ = false;
    Index visible_ = none;    // 가장 안쪽의 보이는 바인딩이다(디버그 낮추기 전용).
};

} // namespace salus::mir::lower_detail
