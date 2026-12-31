// 파서가 만든 Program을 정적으로 검사하고 실행한다.
//
// 설계 개요
// ---------------
// * `Checker`는 모든 정적 규칙(이름, 인수 개수, 타입, 단위, 프레임
//   및 PHI 보호)을 수행하고 `Analysis`를 만든다. 이는 함수 시그니처와
//   각 `Expr*`를 해석된 타입 및 호출/메서드/캐스트 정보에 대응시키는
//   부가 테이블로 이루어진다.
// * `Interpreter`는 그 부가 테이블만 사용해 프로그램을 평가한다. 타입을
//   다시 계산하지 않으므로 검사와 평가가 어긋날 수 없다.
// * `execute`는 실행할 바로 그 프로그램에 대해 항상 검사기를 먼저 실행하므로,
//   정적으로 잘못된 프로그램은 아무 출력도 내지 않는다.
//
// 진단에는 소스 줄, 문자열 리터럴 내용 또는 보호된 데이터의 값이 절대 포함되지 않는다.
// 타입, 단위, 프레임 및 식별자만 언급한다.

#include "analysis.hpp"
#include "arc_storage.hpp"
#include "engine_internal.hpp"
#include "engine_interpreter.hpp"
#include "engine_checker.hpp"
#include "mir_repl.hpp"
#include "duration.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "modules.hpp"
#include "native_text.hpp"
#include "ownership.hpp"
#include "pattern_coverage.hpp"
#include "repl.hpp"
#include "scalar_io.hpp"
#include "scheduler.hpp"
#include "spatial.hpp"
#include "syntax.hpp"
#include "units.hpp"
#include "vector_retain.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace salus {
namespace {

using namespace detail;
using namespace engine_detail;

// ---------------------------------------------------------------------------
// 검사기
// ---------------------------------------------------------------------------


// 모듈 표현식 메타데이터는 모듈만큼 오래 유지된다. 콘솔 셀의
// 트리는 부분 타입 검사 후를 포함해 submit이 반환될 때까지만 유지된다.
struct CellMetadata {
    Analysis& analysis;
    const Statement& cell;
    const CellBindings& bindings;
    std::size_t module_markers;

    void erase(const Pattern& pattern) {
        analysis.patterns.erase(&pattern);
        for (const PatternField& field : pattern.fields) erase(field.pattern);
    }
    void erase(const Expr& e) {
        analysis.exprs.erase(&e);
        for (const MatchArm& arm : e.arms)
            for (const Pattern& pattern : arm.patterns) erase(pattern);
        for (const Expr& arg : e.args) erase(arg);
        for (const Statement& st : e.body) erase(st);
    }
    void erase(const Statement& st) {
        analysis.locals.erase(&st);
        for (const Pattern& pattern : st.patterns) erase(pattern);
        for (const Expr& value : st.values) erase(value);
        if (st.function) erase_function(*st.function);
    }
    void erase_function(const Function& fn) {
        analysis.signatures.erase(&fn);
        analysis.inferred_results.erase(&fn);
        analysis.method_bindings.erase(&fn);
        std::erase(analysis.local_functions, &fn);
        std::erase_if(analysis.element_clone_methods, [&](const auto& entry) { return entry.second == &fn; });
        for (const auto& c : fn.contracts) erase(c.predicate);
        for (const auto& def : fn.defaults) {
            if (def) erase_function(*def);
        }
        for (const Statement& st : fn.body) erase(st);
    }
    static bool keeps_marker(const Type& type, const StructInfo* marker) {
        const Type& leaf = leaf_type(type);
        const auto marker_ptr = marker->coordinate_marker();
        if (marker_ptr && (leaf.frame.marker == marker_ptr || leaf.target.marker == marker_ptr))
            return true;
        if (leaf.structure == marker) return true;
        if (leaf.kind == Kind::FnPtr && leaf.fn_sig) {
            if (keeps_marker(leaf.fn_sig->result, marker)) return true;
            for (const auto& p : leaf.fn_sig->params) {
                if (keeps_marker(p, marker)) return true;
            }
            return false;
        }
        if (leaf.kind != Kind::Struct) return false;
        if (leaf.structure->type_argument) {
            for (const auto& arg : leaf.structure->all_type_arguments()) {
                if (keeps_marker(arg, marker)) return true;
            }
            return false;
        }
        if (const Type* vec_elem = leaf.structure->vector_element()) return keeps_marker(*vec_elem, marker);
        if (leaf.structure->is_tuple())
            return std::ranges::any_of(leaf.structure->fields, [&](const Type& field) { return keeps_marker(field, marker); });
        if (leaf.structure->is_arc() || leaf.structure->is_box())
            return keeps_marker(leaf.structure->fields.front(), marker);
        if (is_option(leaf)) return keeps_marker(option_payload(*leaf.structure), marker);
        if (!is_checked_result(leaf)) return false;
        return keeps_marker(result_success_type(*leaf.structure), marker) ||
               keeps_marker(result_error_type(*leaf.structure), marker);
    }
    ~CellMetadata() {
        erase(cell);
        auto& markers = analysis.local_structures;
        std::unordered_set<const StructInfo*> unused;
        for (auto marker = markers.begin() + module_markers; marker != markers.end(); ++marker) {
            const auto* info = &(*marker)->info;
            const bool bound = std::ranges::any_of(bindings.types.locals, [&](const auto& binding) {
                return keeps_marker(binding.second, info);
            });
            if (!bound) unused.insert(info);
        }
        // 중첩 Result가 다른 Result를 가리킬 수 있어 삭제 대상을 먼저 모두 모은다.
        std::unordered_set<const StructInfo*> expired;
        auto collect_expired = [&](const auto& table) {
            for (const auto& entry : table) {
                const StructInfo& info = entry.second.info;
                if (std::ranges::any_of(unused, [&](const StructInfo* marker) {
                        return keeps_marker(struct_type(info), marker);
                    }))
                    expired.insert(&info);
            }
        };
        collect_expired(analysis.explicit_results);
        collect_expired(analysis.options);
        collect_expired(analysis.arcs);
        collect_expired(analysis.boxes);
        collect_expired(analysis.tuples);
        collect_expired(analysis.vectors);
        for (const auto& [_, instances] : analysis.structure_instances)
            for (const auto& entry : instances) {
                const StructInfo& info = entry.second;
                if (std::ranges::any_of(unused, [&](const StructInfo* marker) {
                        return keeps_marker(struct_type(info), marker);
                    }))
                    expired.insert(&info);
            }
        const auto is_expired = [&](const auto& entry) { return expired.contains(&entry.second.info); };
        std::erase_if(analysis.explicit_results, is_expired);
        std::erase_if(analysis.options, is_expired);
        std::erase_if(analysis.arcs, is_expired);
        std::erase_if(analysis.boxes, is_expired);
        std::erase_if(analysis.tuples, is_expired);
        std::erase_if(analysis.vectors, is_expired);
        for (auto& [_, instances] : analysis.structure_instances)
            std::erase_if(instances, [&](const auto& entry) { return expired.contains(&entry.second); });
        std::erase_if(markers, [&](const auto& marker) {
            return unused.contains(&marker->info);
        });
    }
};

} // namespace

namespace {

bool is_bare_float_type(const TypeExpr& type) {
    switch (type.kind) {
    case TypeExpr::Kind::Empty:
    case TypeExpr::Kind::Unit:
    case TypeExpr::Kind::Quantity:
        return false;
    case TypeExpr::Kind::Named:
        return type.base == "f64" || type.base == "f32";
    case TypeExpr::Kind::Ref:
    case TypeExpr::Kind::Slice:
    case TypeExpr::Kind::RawPtr:
    case TypeExpr::Kind::Optional:
    case TypeExpr::Kind::Array:
        return type.inner && is_bare_float_type(*type.inner);
    case TypeExpr::Kind::Tuple:
    case TypeExpr::Kind::Generic:
        return std::ranges::any_of(type.args, [](const TypeExpr& a) { return is_bare_float_type(a); });
    case TypeExpr::Kind::FnPtr:
        return (type.inner && is_bare_float_type(*type.inner)) ||
               std::ranges::any_of(type.args, [](const TypeExpr& a) { return is_bare_float_type(a); });
    }
    return false;
}

bool contains_bare_float(const detail::Type& t, std::unordered_set<const detail::StructInfo*>& seen) {
    if (t.kind == Kind::RangeValue) return false;
    if ((t.kind == Kind::Number || t.kind == Kind::Float32) && !t.quantity) return true;
    if (t.element && contains_bare_float(*t.element, seen)) return true;
    if (t.kind == Kind::FnPtr && t.fn_sig) {
        if (contains_bare_float(t.fn_sig->result, seen)) return true;
        for (const auto& p : t.fn_sig->params) {
            if (contains_bare_float(p, seen)) return true;
        }
        return false;
    }
    if (t.kind != Kind::Struct || !t.structure) return false;
    if (!seen.insert(t.structure).second) return false;
    if (const Type* vec_elem = t.structure->vector_element(); vec_elem && contains_bare_float(*vec_elem, seen)) return true;
    for (const auto& f : t.structure->fields) {
        if (contains_bare_float(f, seen)) return true;
    }
    for (const auto& a : t.structure->all_type_arguments()) {
        if (contains_bare_float(a, seen)) return true;
    }
    for (const auto& v : t.structure->variants) {
        for (const auto& f : v.fields) {
            if (contains_bare_float(f, seen)) return true;
        }
    }
    return false;
}

bool contains_bare_float(const detail::Type& t) {
    std::unordered_set<const detail::StructInfo*> seen;
    return contains_bare_float(t, seen);
}

bool contains_heap_clone_type(const detail::Type& t, std::unordered_set<const detail::StructInfo*>& seen) {
    if (t.owned_text || is_live_handle(t.kind) || t.kind == Kind::Channel) return true;
    if (t.element && contains_heap_clone_type(*t.element, seen)) return true;
    if (t.kind != Kind::Struct || !t.structure) return false;
    if (!seen.insert(t.structure).second) return false;
    const auto* s = t.structure;
    if (s->is_vector() || s->is_arc() || s->is_box() || s->is_sync()) return true;
    for (const auto& f : s->fields) {
        if (contains_heap_clone_type(f, seen)) return true;
    }
    for (const auto& v : s->variants) {
        for (const auto& f : v.fields) {
            if (contains_heap_clone_type(f, seen)) return true;
        }
    }
    return false;
}

bool contains_heap_clone_type(const detail::Type& t) {
    std::unordered_set<const detail::StructInfo*> seen;
    return contains_heap_clone_type(t, seen);
}

bool is_dynamic_alloc_call(const Expr& e) {
    if (e.path_generic) {
        const auto& pg = *e.path_generic;
        return (pg.base == "Vec" && pg.rest == "::new") ||
               (pg.base == "Arc" && (pg.rest == "::new" || pg.rest == "::clone")) ||
               (pg.base == "Box" && (pg.rest == "::new" || pg.rest == "::clone")) ||
               (pg.base == "Mutex" && pg.rest == "::new") ||
               (pg.base == "RwLock" && pg.rest == "::new");
    }
    const std::string_view path = e.text;
    return path == "String::from" ||
           path == "bytes::new" || path == "bytes::from_text" || path == "bytes::push" ||
           path == "bytes::to_text" || path == "map::new" || path == "map::keys" ||
           path == "text::replace" || path == "text::trim" || path == "text::slice" ||
           path == "text::field" || path == "json::parse" || path == "json::get_str" ||
           path == "json::escape" || path == "json::get_num_str" || path == "io::read_line" ||
           path == "Vec::new" || path == "Arc::new" || path == "Arc::clone" ||
           path == "Box::new" || path == "Box::clone" ||
           path == "Secret::new" ||
           path == "Mutex::new" || path == "RwLock::new";
}

bool is_dynamic_alloc_expr(const Expr& e, const detail::Analysis* analysis) {
    if (analysis) {
        if (const auto it = analysis->exprs.find(&e); it != analysis->exprs.end()) {
            const auto& info = it->second;
            switch (info.builtin) {
            case Builtin::StringFrom:
            case Builtin::ReadLine:
            case Builtin::VecNew:
            case Builtin::ArcNew:
            case Builtin::BoxNew:
            case Builtin::SecretNew:
            case Builtin::MutexNew:
            case Builtin::RwLockNew:
            case Builtin::TextField:
            case Builtin::TextTrim:
            case Builtin::TextReplace:
            case Builtin::TextSlice:
                return true;
            case Builtin::LiveIo:
                return salus::live_io::allocates_memory(info.live_op);
            default:
                break;
            }
            if (info.method == Method::VecPush || info.method == Method::VecMap ||
                info.method == Method::VecFilter || info.method == Method::VecClone ||
                info.method == Method::ArcClone || info.method == Method::BoxClone)
                return true;
            if ((info.method == Method::OptionClone || info.method == Method::PhiClone) &&
                contains_heap_clone_type(info.type))
                return true;
            if (info.method == Method::Into && info.type.owned_text) return true;
            if ((info.method == Method::Clone || (e.kind == Expr::Kind::Method && e.text == "clone")) &&
                !e.args.empty()) {
                if (const auto rit = analysis->exprs.find(&e.args.front()); rit != analysis->exprs.end()) {
                    if (contains_heap_clone_type(rit->second.type)) return true;
                }
            }
        }
        if (e.kind == Expr::Kind::Call) {
            const auto it = analysis->exprs.find(&e);
            if (it != analysis->exprs.end() && it->second.callee) return false;
        }
    }
    return e.kind == Expr::Kind::Call && is_dynamic_alloc_call(e);
}

bool is_task_concurrency_expr(const Expr& e, const detail::Analysis* analysis) {
    if (e.kind == Expr::Kind::Await || e.kind == Expr::Kind::AsyncMove || e.closure_async ||
        e.kind == Expr::Kind::Scope || e.kind == Expr::Kind::Timeout || e.for_await.has_value()) {
        return true;
    }
    if (e.kind == Expr::Kind::Call && e.text.starts_with("task::")) return true;
    if (analysis) {
        if (const auto it = analysis->exprs.find(&e); it != analysis->exprs.end()) {
            const auto& info = it->second;
            switch (info.builtin) {
            case Builtin::ChannelBounded:
            case Builtin::SleepUntil:
            case Builtin::ClockNow:
            case Builtin::AtomicNew:
            case Builtin::CellNew:
            case Builtin::TaskSupervise:
                return true;
            default:
                break;
            }
            switch (info.method) {
            case Method::ChannelSend:
            case Method::ChannelRecv:
            case Method::Spawn:
            case Method::SpawnJob:
            case Method::NextJob:
            case Method::AtomicLoad:
            case Method::AtomicStore:
            case Method::CellGet:
            case Method::CellSet:
                return true;
            default:
                break;
            }
        }
    }
    return false;
}

bool is_plaintext_net_primitive(std::string_view path) {
    return path == "tcp::listen_loopback_plaintext" || path == "tcp::listen_addr" ||
           path == "tcp::connect_loopback_plaintext" || path == "tcp::try_connect_loopback_plaintext" ||
           path == "tcp::connect_addr" || path == "tcp::try_connect_addr" ||
           path == "http::request" || path == "http::request_ex" ||
           path == "http::request_raii" || path == "http::request_ex_raii" ||
           path == "dicom::c_echo" || path == "dicom::c_store" ||
           path == "dicom::echo_scp_start" || path == "dicom::echo_scp_start_bind" ||
           path == "dicom::store_scp_start" || path == "dicom::store_scp_start_bind" ||
           path == "net::listen" || path == "net::connect" || path == "net::try_connect";
}

std::optional<std::string> plaintext_net_callee_name(
    const Expr& e, const Program& program, const detail::Analysis* analysis,
    const std::function<const Function*(const Function*)>& origin_of) {
    if (e.kind == Expr::Kind::Call) {
        if (is_plaintext_net_primitive(e.text)) return e.text;
        if (!analysis) return std::nullopt;
        const auto it = analysis->exprs.find(&e);
        if (it == analysis->exprs.end()) return std::nullopt;
        const Function* callee = origin_of(it->second.callee);
        if (!callee || callee->pos.file == e.pos.file || callee->pos.file >= program.modules.size()) {
            return std::nullopt;
        }
        const std::string& mod = program.modules[callee->pos.file].name;
        if (mod == "salus.http" && (callee->name == "request" || callee->name == "request_ex" ||
                                    callee->name == "request_raii" || callee->name == "request_ex_raii")) {
            return "http::" + callee->name;
        }
        if (mod == "salus.dicom" &&
            (callee->name == "c_echo" || callee->name == "c_store" ||
             callee->name == "echo_scp_start" || callee->name == "echo_scp_start_bind" ||
             callee->name == "store_scp_start" || callee->name == "store_scp_start_bind")) {
            return "dicom::" + callee->name;
        }
        if (mod == "salus.net" &&
            (callee->name == "listen" || callee->name == "connect" || callee->name == "try_connect")) {
            return "net::" + callee->name;
        }
    } else if (e.kind == Expr::Kind::Method && e.text == "c_store" && analysis) {
        const auto it = analysis->exprs.find(&e);
        if (it == analysis->exprs.end()) return std::nullopt;
        const Function* callee = origin_of(it->second.callee);
        if (callee && callee->associated_type == "DicomDataset" &&
            callee->pos.file != e.pos.file && callee->pos.file < program.modules.size() &&
            program.modules[callee->pos.file].name == "salus.dicom") {
            return std::string("DicomDataset::c_store");
        }
    }
    return std::nullopt;
}

std::unordered_map<const Function*, const Function*> collect_method_origins(const detail::Analysis* analysis) {
    std::unordered_map<const Function*, const Function*> method_origins;
    if (analysis) {
        for (const auto& inst : analysis->method_instances) {
            if (inst && inst->origin) method_origins.emplace(&inst->body, inst->origin);
        }
    }
    return method_origins;
}

std::set<std::string> collect_init_functions(const Program& program) {
    std::set<std::string> init_fns;
    for (const auto& fn : program.functions) {
        if (fn.is_init) {
            init_fns.insert(fn.name);
            if (!fn.associated_type.empty()) init_fns.insert(fn.associated_type + "::" + fn.name);
        }
    }
    return init_fns;
}

class StaticClassCBoxClassifier {
public:
    explicit StaticClassCBoxClassifier(const detail::Analysis& analysis) {
        auto mark_repr_c = [&](auto& self, const detail::Type& t) -> void {
            if (t.kind == Kind::Array && t.element) {
                repr_c_array_ids_.insert(detail::type_identity(t));
                self(self, *t.element);
            } else if (t.kind == Kind::Struct && t.structure && t.structure->repr_c) {
                for (const auto& f : t.structure->fields) self(self, f);
            }
        };
        for (const auto& [_, info] : analysis.structures) {
            if (info.repr_c) {
                for (const auto& f : info.fields) mark_repr_c(mark_repr_c, f);
            }
        }
        for (const auto& [_, instances] : analysis.structure_instances) {
            for (const auto& entry : instances) {
                const auto& info = entry.second;
                if (info.repr_c) {
                    for (const auto& f : info.fields) mark_repr_c(mark_repr_c, f);
                }
            }
        }

        std::vector<const detail::StructInfo*> all_structs;
        auto push_struct = [&](const detail::StructInfo* s) {
            if (s) all_structs.push_back(s);
        };
        for (const auto& [_, info] : analysis.structures) push_struct(&info);
        for (const auto& [_, e] : analysis.explicit_results) push_struct(&e.info);
        for (const auto& [_, e] : analysis.options) push_struct(&e.info);
        for (const auto& [_, e] : analysis.arcs) push_struct(&e.info);
        for (const auto& [_, e] : analysis.boxes) push_struct(&e.info);
        for (const auto& [_, e] : analysis.mutexes) push_struct(&e.info);
        for (const auto& [_, e] : analysis.mutex_guards) push_struct(&e.info);
        for (const auto& [_, e] : analysis.rwlocks) push_struct(&e.info);
        for (const auto& [_, e] : analysis.rwlock_read_guards) push_struct(&e.info);
        for (const auto& [_, e] : analysis.rwlock_write_guards) push_struct(&e.info);
        for (const auto& [_, instances] : analysis.structure_instances) {
            for (const auto& entry : instances) push_struct(&entry.second);
        }
        for (const auto& [_, e] : analysis.tuples) push_struct(&e.info);
        for (const auto& s : analysis.local_structures) push_struct(&s->info);
        for (const auto& [_, e] : analysis.vectors) push_struct(&e.info);
        for (const auto& cl : analysis.closures) {
            if (cl) {
                push_struct(&cl->environment.info);
                if (cl->future) push_struct(&cl->future->info);
            }
        }

        auto check_cell_limit = [&](const detail::Type& member, bool& changed) {
            const Layout ml = classify(member, false);
            if (ml.boxed) return;
            if (ml.size <= 24u && !type_needs_drop(member)) return;
            if ((member.kind == Kind::Struct || member.kind == Kind::Closure) && member.structure) {
                if (forced_boxed_structs_.insert(member.structure).second) {
                    cache_.clear();
                    changed = true;
                }
            } else if (member.kind == Kind::Array) {
                if (forced_boxed_arrays_.insert(detail::type_identity(member)).second) {
                    cache_.clear();
                    changed = true;
                }
            }
        };

        auto walk_boxed_arrays_in_type = [&](auto& self, const detail::Type& t, bool& changed) -> void {
            if (t.kind == Kind::Array && t.element) {
                if (classify(t, false).boxed) check_cell_limit(*t.element, changed);
                self(self, *t.element, changed);
            } else if ((t.kind == Kind::Struct || t.kind == Kind::Closure) && t.structure &&
                       struct_visiting_.insert(t.structure).second) {
                for (const auto& f : t.structure->fields) self(self, f, changed);
                for (const auto& v : t.structure->variants) {
                    for (const auto& f : v.fields) self(self, f, changed);
                }
                if (const Type* vec_elem = t.structure->vector_element()) self(self, *vec_elem, changed);
                if (const Type* sp = t.structure->sync_payload()) self(self, *sp, changed);
                struct_visiting_.erase(t.structure);
            }
        };

        bool changed = true;
        while (changed) {
            changed = false;
            for (const detail::StructInfo* s : all_structs) {
                if (!classify_struct(s).boxed) continue;
                for (const auto& f : s->fields) check_cell_limit(f, changed);
                if (const Type* vec_elem = s->vector_element()) check_cell_limit(*vec_elem, changed);
                if (const Type* sp = s->sync_payload()) check_cell_limit(*sp, changed);
                for (const auto& v : s->variants) {
                    for (const auto& f : v.fields) check_cell_limit(f, changed);
                }
            }
            for (const detail::StructInfo* s : all_structs) {
                for (const auto& f : s->fields) walk_boxed_arrays_in_type(walk_boxed_arrays_in_type, f, changed);
                if (const Type* vec_elem = s->vector_element()) {
                    walk_boxed_arrays_in_type(walk_boxed_arrays_in_type, *vec_elem, changed);
                }
                if (const Type* sp = s->sync_payload()) {
                    walk_boxed_arrays_in_type(walk_boxed_arrays_in_type, *sp, changed);
                }
                for (const auto& v : s->variants) {
                    for (const auto& f : v.fields) walk_boxed_arrays_in_type(walk_boxed_arrays_in_type, f, changed);
                }
            }
            for (const auto& [_, info] : analysis.exprs) {
                walk_boxed_arrays_in_type(walk_boxed_arrays_in_type, info.type, changed);
            }
        }
    }

    bool is_boxed(const detail::Type& t, bool in_repr_c = false) {
        return classify(t, in_repr_c).boxed;
    }

private:
    struct Layout {
        bool boxed = false;
        std::size_t size = 0;
        std::size_t align = 1;
    };

    static std::size_t align_up(std::size_t offset, std::size_t alignment) {
        return (offset + alignment - 1) & ~(alignment - 1);
    }

    bool type_needs_drop(const detail::Type& t) {
        if (t.kind == Kind::Array) {
            return t.length > 0 && t.element && type_needs_drop(*t.element);
        }
        if ((t.kind == Kind::Struct || t.kind == Kind::Closure) && t.structure) {
            return struct_needs_drop(t.structure);
        }
        return false;
    }

    bool struct_needs_drop(const detail::StructInfo* s) {
        if (!s) return false;
        if (s->effective_destructor() != nullptr) return true;
        if (!drop_visiting_.insert(s).second) return false;
        bool drop = false;
        for (const auto& f : s->fields) {
            if (type_needs_drop(f)) {
                drop = true;
                break;
            }
        }
        if (!drop) {
            for (const auto& v : s->variants) {
                for (const auto& f : v.fields) {
                    if (type_needs_drop(f)) {
                        drop = true;
                        break;
                    }
                }
                if (drop) break;
            }
        }
        drop_visiting_.erase(s);
        return drop;
    }

    Layout classify_leaf_kind(Kind k, const detail::Type& raw) {
        switch (k) {
        case Kind::Int8:
        case Kind::UInt8:
        case Kind::Bool:
            return {false, 1, 1};
        case Kind::Int16:
        case Kind::UInt16:
            return {false, 2, 2};
        case Kind::Char:
        case Kind::Int32:
        case Kind::UInt32:
        case Kind::Float32:
        case Kind::JobPriority:
        case Kind::RoundingMode:
        case Kind::Channel:
        case Kind::TaskScope:
        case Kind::Atomic:
            return {false, 4, 4};
        case Kind::USize:
        case Kind::Int64:
        case Kind::UInt64:
        case Kind::Number:
        case Kind::RawPtr:
        case Kind::Ref:
        case Kind::FnPtr:
            return {false, 8, 8};
        case Kind::Slice:
            return {false, 16, 8};
        case Kind::Text:
        case Kind::LoincCode:
        case Kind::SnomedCode:
        case Kind::Kcd8Code:
        case Kind::Kcd9Code:
        case Kind::PatientId:
            if (raw.owned_text) return {true, 0, 1};
            return {false, 8, 8};
        case Kind::Phi:
            if (raw.element) return classify(*raw.element, false);
            return {false, 8, 8};
        case Kind::Secret:
            return {true, 0, 1};
        case Kind::Cell:
            if (raw.element) return classify(*raw.element, false);
            return {false, 4, 4};
        case Kind::RangeValue:
            if (raw.structure && raw.structure->bounded_range()) {
                return classify_leaf_kind(detail::scalar_storage_kind(raw), raw);
            }
            return {true, 0, 1};
        case Kind::Point:
        case Kind::Range:
            return {false, 24, 8};
        case Kind::Affine:
            return {false, 1, 1};
        case Kind::IntVar:
        case Kind::FloatVar:
            return {false, 8, 8};
        default:
            return {true, 0, 1};
        }
    }

    Layout classify_struct(const detail::StructInfo* s) {
        if (!s || forced_boxed_structs_.contains(s)) return {true, 0, 1};
        if (const auto it = cache_.find(s); it != cache_.end()) return it->second;
        if (!visiting_.insert(s).second) return {true, 0, 1};
        Layout res{true, 0, 1};
        if (!(s->is_vector() || s->is_arc() || s->is_box() || s->is_sync() || s->owned_future() != nullptr)) {
            if (s->variants.empty()) {
                if (s->fields.empty()) {
                    res = {false, 1, 1};
                } else {
                    std::size_t off = 0;
                    std::size_t max_a = 1;
                    bool ok = true;
                    for (const auto& f : s->fields) {
                        const Layout fl = classify(f, s->repr_c);
                        if (fl.boxed) {
                            ok = false;
                            break;
                        }
                        off = align_up(off, fl.align) + fl.size;
                        max_a = std::max(max_a, fl.align);
                    }
                    if (s->effective_destructor() != nullptr) {
                        off = align_up(off, 1) + 1;
                    }
                    const std::size_t total_sz = align_up(off, max_a);
                    const std::size_t cap = s->repr_c ? 65536u : salus::kMaxUnboxedStackBytes;
                    if (ok && total_sz <= cap) res = {false, total_sz, max_a};
                }
            } else {
                std::size_t max_vsz = 4;
                std::size_t max_val = 4;
                bool ok = true;
                for (const auto& v : s->variants) {
                    std::size_t off = 4; // discriminant _tag : i32
                    std::size_t val = 4;
                    for (const auto& f : v.fields) {
                        if (f.kind == Kind::Void || f.kind == Kind::Never) continue;
                        const Layout fl = classify(f, false);
                        if (fl.boxed) {
                            ok = false;
                            break;
                        }
                        off = align_up(off, fl.align) + fl.size;
                        val = std::max(val, fl.align);
                    }
                    if (!ok) break;
                    max_vsz = std::max(max_vsz, align_up(off, val));
                    max_val = std::max(max_val, val);
                }
                const std::size_t total_sz = align_up(max_vsz, max_val);
                if (ok && total_sz <= salus::kMaxUnboxedStackBytes) res = {false, total_sz, max_val};
            }
        }
        visiting_.erase(s);
        cache_.emplace(s, res);
        return res;
    }

    Layout classify(const detail::Type& t, bool in_repr_c) {
        if (t.kind == Kind::Array) {
            if (t.length <= 0 || !t.element) return {true, 0, 1};
            if (!in_repr_c && forced_boxed_arrays_.contains(detail::type_identity(t))) {
                return {true, 0, 1};
            }
            const Layout elem = classify(*t.element, false);
            if (elem.boxed) return {true, 0, 1};
            const std::size_t stride = align_up(elem.size, elem.align);
            const std::size_t total_sz = stride * static_cast<std::size_t>(t.length);
            const std::size_t cap = salus::kMaxUnboxedStackBytes;
            if (total_sz > cap) return {true, 0, 1};
            return {false, total_sz, elem.align};
        }
        if (t.kind == Kind::Struct || t.kind == Kind::Closure) {
            return classify_struct(t.structure);
        }
        return classify_leaf_kind(t.kind, t);
    }

    std::unordered_set<std::string> repr_c_array_ids_;
    std::unordered_set<const detail::StructInfo*> forced_boxed_structs_;
    std::unordered_set<std::string> forced_boxed_arrays_;
    std::unordered_map<const detail::StructInfo*, Layout> cache_;
    std::unordered_set<const detail::StructInfo*> visiting_;
    std::unordered_set<const detail::StructInfo*> drop_visiting_;
    std::unordered_set<const detail::StructInfo*> struct_visiting_;
};

char safety_class_of_pos(const Program& program, const Position& pos, std::optional<char> cli_cls) {
    const std::optional<char> mod_cls =
        pos.file < program.modules.size() ? program.modules[pos.file].safety_class : program.safety_class;
    return stricter_safety_class(mod_cls, cli_cls);
}

bool hal_approved_of_pos(const Program& program, const Position& pos) {
    if (pos.file < program.modules.size()) {
        return program.modules[pos.file].hal_approved && program.modules[pos.file].safety_class == 'C';
    }
    return program.hal_approved && program.safety_class == 'C';
}

bool pattern_binds_name(const Pattern& pat, std::string_view a, std::string_view b) {
    if (pat.kind == Pattern::Kind::Binding && (pat.path == a || pat.path == b)) return true;
    for (const auto& f : pat.fields) {
        if (pattern_binds_name(f.pattern, a, b)) return true;
    }
    return false;
}

bool body_preserves_seq_and_idx(const Expr& body, std::string_view idx_var, std::string_view seq_var);

bool stmt_preserves_seq_and_idx(const Statement& st, std::string_view idx_var, std::string_view seq_var) {
    if (st.kind == Statement::Kind::Let && (st.name == idx_var || st.name == seq_var)) return false;
    for (const auto& p : st.patterns) {
        if (pattern_binds_name(p, idx_var, seq_var)) return false;
    }
    for (const auto& v : st.values) {
        if (!body_preserves_seq_and_idx(v, idx_var, seq_var)) return false;
    }
    return true;
}

bool body_preserves_seq_and_idx(const Expr& e, std::string_view idx_var, std::string_view seq_var) {
    if (e.kind == Expr::Kind::Assign && !e.args.empty() && e.args[0].kind == Expr::Kind::Name &&
        (e.args[0].text == idx_var || e.args[0].text == seq_var)) {
        return false;
    }
    for (const auto& arm : e.arms) {
        for (const auto& p : arm.patterns) {
            if (pattern_binds_name(p, idx_var, seq_var)) return false;
        }
    }
    for (const auto& arg : e.args) {
        if (!body_preserves_seq_and_idx(arg, idx_var, seq_var)) return false;
    }
    for (const auto& st : e.body) {
        if (!stmt_preserves_seq_and_idx(st, idx_var, seq_var)) return false;
    }
    return true;
}

bool is_statically_bounded_class_c_index(
    const Expr& e, const detail::Analysis& analysis,
    const std::vector<std::pair<std::string, std::string>>& bounded_seq_loops) {
    if (e.args.size() != 2) return false;
    const auto ait = analysis.exprs.find(&e.args[0]);
    if (ait == analysis.exprs.end()) return false;
    const detail::Type& arr_ref = ait->second.type.referent();
    const Expr& idx_expr = e.args[1];
    if ((arr_ref.kind == Kind::Array || arr_ref.kind == Kind::Slice) &&
        e.args[0].kind == Expr::Kind::Name && idx_expr.kind == Expr::Kind::Name) {
        for (const auto& [loop_idx, loop_seq] : bounded_seq_loops) {
            if (loop_idx == idx_expr.text && loop_seq == e.args[0].text) return true;
        }
    }
    if (arr_ref.kind != Kind::Array || arr_ref.length <= 0) return false;
    if (idx_expr.kind == Expr::Kind::Number && idx_expr.unit.empty() && !idx_expr.text.empty()) {
        bool all_digits = true;
        std::int64_t val = 0;
        for (char ch : idx_expr.text) {
            if (ch == '_') continue;
            if (ch < '0' || ch > '9') {
                all_digits = false;
                break;
            }
            if (val > 1000000000LL) {
                all_digits = false;
                break;
            }
            val = val * 10 + (ch - '0');
        }
        if (all_digits && val >= 0 && val < static_cast<std::int64_t>(arr_ref.length)) {
            return true;
        }
    }
    if (const auto rit = analysis.exprs.find(&idx_expr); rit != analysis.exprs.end()) {
        const detail::Type& rty = rit->second.type.referent();
        if (rty.kind == Kind::RangeValue && rty.structure && rty.structure->bounded_range()) {
            if (const auto* ib =
                    std::get_if<detail::RangeBounds<std::int64_t>>(&rty.structure->bounded_range()->bounds)) {
                const std::int64_t max_val = ib->inclusive ? ib->upper : (ib->upper - 1);
                if (ib->lower >= 0 && max_val < static_cast<std::int64_t>(arr_ref.length)) {
                    return true;
                }
            }
        }
    }
    return false;
}

void check_class_c_static_boxing_expr(StaticClassCBoxClassifier& classifier,
                                      const detail::Analysis& analysis,
                                      const std::function<char(const Position&)>& safety_class_of,
                                      const Expr& e, bool in_init);

void check_class_c_static_boxing_function(StaticClassCBoxClassifier& classifier,
                                          const detail::Analysis& analysis,
                                          const std::function<char(const Position&)>& safety_class_of,
                                          const Function& fn, bool allow_init);

void check_class_c_static_boxing_stmt(StaticClassCBoxClassifier& classifier,
                                      const detail::Analysis& analysis,
                                      const std::function<char(const Position&)>& safety_class_of,
                                      const Statement& st, bool in_init) {
    for (const Expr& v : st.values) check_class_c_static_boxing_expr(classifier, analysis, safety_class_of, v, in_init);
    if (st.function) {
        check_class_c_static_boxing_function(classifier, analysis, safety_class_of, *st.function, true);
    }
}

bool is_runtime_owned_array(const detail::Type& type) {
    const detail::Type* leaf = &leaf_type(type);
    if (leaf->kind == Kind::Phi && leaf->element) leaf = &leaf_type(*leaf->element);
    return leaf->kind == Kind::Struct || leaf->kind == Kind::Closure || leaf->kind == Kind::Cell ||
           is_live_handle(leaf->kind);
}

bool contains_boxed_option_clone(StaticClassCBoxClassifier& classifier, const detail::Type& t) {
    const detail::Type* cur = &t.referent();
    while (cur->kind == Kind::Phi && cur->element) cur = cur->element.get();
    return cur->kind == Kind::Struct && cur->structure && cur->structure->is_option() &&
           classifier.is_boxed(*cur);
}

void check_class_c_static_boxing_expr(StaticClassCBoxClassifier& classifier,
                                      const detail::Analysis& analysis,
                                      const std::function<char(const Position&)>& safety_class_of,
                                      const Expr& e, bool in_init) {
    const bool is_closure = e.kind == Expr::Kind::Closure ||
                            e.kind == Expr::Kind::MoveClosure ||
                            e.kind == Expr::Kind::AsyncMove;
    const bool is_closure_body = is_closure || e.closure_invocation;
    if (!in_init) {
        if (e.kind == Expr::Kind::Array || e.kind == Expr::Kind::Repeat) {
            if (const auto it = analysis.exprs.find(&e); it != analysis.exprs.end()) {
                if (classifier.is_boxed(it->second.type)) {
                    throw Diagnostic{
                        e.pos, "E_PROFILE",
                        "implicit dynamic allocation (boxed array) is forbidden outside #[init] in IEC 62304 Class C [CL-13]"};
                }
            }
        } else if (e.kind == Expr::Kind::Construct || e.kind == Expr::Kind::Tuple) {
            if (const auto it = analysis.exprs.find(&e); it != analysis.exprs.end()) {
                if (classifier.is_boxed(it->second.type)) {
                    throw Diagnostic{
                        e.pos, "E_PROFILE",
                        "implicit dynamic allocation (boxed object) is forbidden outside #[init] in IEC 62304 Class C [CL-13]"};
                }
            }
        } else if ((e.kind == Expr::Kind::Call || e.kind == Expr::Kind::Name) &&
                   e.kind != Expr::Kind::Closure) {
            if (const auto it = analysis.exprs.find(&e); it != analysis.exprs.end()) {
                if (it->second.variant && classifier.is_boxed(it->second.type)) {
                    throw Diagnostic{
                        e.pos, "E_PROFILE",
                        "implicit dynamic allocation (boxed object) is forbidden outside #[init] in IEC 62304 Class C [CL-13]"};
                }
            }
        } else if (is_closure) {
            if (const auto it = analysis.exprs.find(&e); it != analysis.exprs.end()) {
                if (classifier.is_boxed(it->second.type)) {
                    throw Diagnostic{
                        e.pos, "E_PROFILE",
                        "implicit dynamic allocation (boxed object) is forbidden outside #[init] in IEC 62304 Class C [CL-13]"};
                }
            }
        } else if (e.kind == Expr::Kind::Method) {
            if (const auto it = analysis.exprs.find(&e); it != analysis.exprs.end()) {
                if ((it->second.method == Method::OptionClone || it->second.method == Method::PhiClone) &&
                    contains_boxed_option_clone(classifier, it->second.type)) {
                    throw Diagnostic{
                        e.pos, "E_PROFILE",
                        "implicit dynamic allocation (boxed object) is forbidden outside #[init] in IEC 62304 Class C [CL-13]"};
                }
            }
        } else if (e.kind == Expr::Kind::Assign && !e.args.empty() &&
                   e.args.front().kind == Expr::Kind::Index && !e.args.front().args.empty()) {
            const Expr& arr_expr = e.args.front().args.front();
            if (const auto it = analysis.exprs.find(&arr_expr); it != analysis.exprs.end()) {
                const detail::Type& arr_ty = it->second.type;
                if (arr_ty.kind == Kind::Array && !is_runtime_owned_array(arr_ty) && classifier.is_boxed(arr_ty)) {
                    throw Diagnostic{
                        e.pos, "E_PROFILE",
                        "implicit dynamic allocation (array copy-on-write allocation) is forbidden outside #[init] in IEC 62304 Class C [CL-13]"};
                }
            }
        }
    }
    for (const Expr& arg : e.args) check_class_c_static_boxing_expr(classifier, analysis, safety_class_of, arg, is_closure ? false : in_init);
    for (const Statement& st : e.body) check_class_c_static_boxing_stmt(classifier, analysis, safety_class_of, st, is_closure_body ? false : in_init);
}

void check_class_c_static_boxing_function(StaticClassCBoxClassifier& classifier,
                                          const detail::Analysis& analysis,
                                          const std::function<char(const Position&)>& safety_class_of,
                                          const Function& fn, bool allow_init) {
    if (fn.is_test || fn.is_test_only || safety_class_of(fn.pos) != 'C') return;
    const bool body_in_init = allow_init && fn.is_init;
    for (const auto& c : fn.contracts) {
        check_class_c_static_boxing_expr(classifier, analysis, safety_class_of, c.predicate, false);
    }
    for (const auto& def : fn.defaults) {
        if (def && !def->is_init) {
            for (const auto& c : def->contracts) {
                check_class_c_static_boxing_expr(classifier, analysis, safety_class_of, c.predicate, false);
            }
            for (const Statement& st : def->body) {
                check_class_c_static_boxing_stmt(classifier, analysis, safety_class_of, st, false);
            }
        }
    }
    for (const Statement& st : fn.body) {
        check_class_c_static_boxing_stmt(classifier, analysis, safety_class_of, st, body_in_init);
    }
}

void enforce_pre_typecheck_profile_bans_stmt(const Program& program, std::optional<char> cli_cls,
                                             const Statement& st, char cls);

void enforce_pre_typecheck_profile_bans_expr(const Program& program, std::optional<char> cli_cls,
                                             const Expr& e, char cls) {
    if (e.kind == Expr::Kind::Call && e.text == "panic") {
        throw Diagnostic{
            e.pos, "E_PROFILE",
            "explicit `panic` is forbidden in IEC 62304 Class " + std::string(1, cls) + " [CL-13]"};
    }
    if (e.kind == Expr::Kind::Method && (e.text == "unwrap" || e.text == "expect")) {
        throw Diagnostic{
            e.pos, "E_PROFILE",
            "`." + e.text + "()` is forbidden in IEC 62304 Class " + std::string(1, cls) + " [CL-13]"};
    }
    for (const Expr& arg : e.args) enforce_pre_typecheck_profile_bans_expr(program, cli_cls, arg, cls);
    for (const Statement& st : e.body) enforce_pre_typecheck_profile_bans_stmt(program, cli_cls, st, cls);
}

void enforce_pre_typecheck_profile_bans_stmt(const Program& program, std::optional<char> cli_cls,
                                             const Statement& st, char cls) {
    if (cls != 'B' && cls != 'C') return;
    for (const Expr& v : st.values) enforce_pre_typecheck_profile_bans_expr(program, cli_cls, v, cls);
    if (st.function) {
        const Function& lf = *st.function;
        if (!lf.is_test && !lf.is_test_only) {
            const char lf_cls = safety_class_of_pos(program, lf.pos, cli_cls);
            if (lf_cls == 'B' || lf_cls == 'C') {
                for (const auto& c : lf.contracts) enforce_pre_typecheck_profile_bans_expr(program, cli_cls, c.predicate, lf_cls);
                for (const auto& def : lf.defaults) {
                    if (def && !def->is_test && !def->is_test_only) {
                        for (const auto& c : def->contracts) {
                            enforce_pre_typecheck_profile_bans_expr(program, cli_cls, c.predicate, lf_cls);
                        }
                        for (const Statement& child : def->body) {
                            enforce_pre_typecheck_profile_bans_stmt(program, cli_cls, child, lf_cls);
                        }
                    }
                }
                for (const Statement& child : lf.body) enforce_pre_typecheck_profile_bans_stmt(program, cli_cls, child, lf_cls);
            }
        }
    }
}

void enforce_pre_typecheck_profile_bans(const Program& program, std::optional<char> cli_cls) {
    auto safety_class_of = [&](const Position& pos) -> char {
        return safety_class_of_pos(program, pos, cli_cls);
    };
    std::function<void(const Function&)> walk_fn = [&](const Function& fn) {
        if (fn.is_test || fn.is_test_only) return;
        const char cls = safety_class_of(fn.pos);
        if (cls != 'B' && cls != 'C') return;
        for (const auto& c : fn.contracts) enforce_pre_typecheck_profile_bans_expr(program, cli_cls, c.predicate, cls);
        for (const auto& def : fn.defaults) {
            if (def) walk_fn(*def);
        }
        for (const Statement& st : fn.body) enforce_pre_typecheck_profile_bans_stmt(program, cli_cls, st, cls);
    };
    for (const Function& fn : program.functions) walk_fn(fn);
    for (const Constant& c : program.constants) {
        if (c.is_test_only || !c.initializer) continue;
        const char cls = safety_class_of(c.pos);
        if (cls == 'B' || cls == 'C') {
            enforce_pre_typecheck_profile_bans_expr(program, cli_cls, *c.initializer, cls);
        }
    }
    for (const Structure& st : program.structures) {
        if (st.destructor && !st.is_test_only) walk_fn(*st.destructor);
    }
}

void enforce_class_c_static_boxing(const Program& program, const detail::Analysis& analysis,
                                   std::optional<char> cli_cls) {
    auto safety_class_of = [&](const Position& pos) -> char {
        return safety_class_of_pos(program, pos, cli_cls);
    };

    StaticClassCBoxClassifier classifier(analysis);
    for (const Function& fn : program.functions) {
        check_class_c_static_boxing_function(classifier, analysis, safety_class_of, fn, true);
    }
    for (const auto& inst : analysis.method_instances) {
        if (!inst || !inst->origin || inst->origin->is_test || inst->origin->is_test_only) continue;
        check_class_c_static_boxing_function(classifier, analysis, safety_class_of, inst->body, true);
    }
    for (const auto& cl : analysis.closures) {
        if (!cl) continue;
        check_class_c_static_boxing_function(classifier, analysis, safety_class_of, cl->body, false);
    }
    for (const Structure& st : program.structures) {
        if (st.destructor && !st.is_test_only) {
            check_class_c_static_boxing_function(classifier, analysis, safety_class_of, *st.destructor, true);
        }
    }
}

void enforce_statement_body_safety_class(
    const Program& program, const Statement& root_stmt, char cls, bool is_test, bool is_init, bool is_main,
    const std::set<std::string>& init_fns,
    const detail::Analysis* analysis,
    const std::unordered_map<const Function*, const Function*>& method_origins,
    std::vector<std::pair<std::string, Position>>& callees_out);

void enforce_function_safety_class(
    const Program& program, const Function& fn, char cls,
    const std::set<std::string>& init_fns,
    bool in_destructor,
    const detail::Analysis* analysis,
    const std::unordered_map<const Function*, const Function*>& method_origins,
    std::vector<std::pair<std::string, Position>>& callees_out);

struct InitCloneHit {
    const Function* callee = nullptr;
    bool in_implicit_loop = false;
};

template <class OriginFn>
InitCloneHit find_init_element_clone_callee(const detail::Type& type,
                                            const detail::Analysis& analysis,
                                            const OriginFn& origin_of,
                                            std::unordered_set<const detail::StructInfo*>& seen,
                                            bool in_implicit_loop = false) {
    const detail::Type& base = type.referent();
    if (base.kind == Kind::Phi && base.element) {
        return find_init_element_clone_callee(*base.element, analysis, origin_of, seen, in_implicit_loop);
    }
    if (base.kind != Kind::Struct || !base.structure) return {};
    const auto* s = base.structure;
    if (!seen.insert(s).second) return {};
    if (const Type* vec_elem = s->vector_element()) {
        return find_init_element_clone_callee(*vec_elem, analysis, origin_of, seen, true);
    }
    if (s->is_option() && !s->variants.empty() && !s->variants.front().fields.empty()) {
        return find_init_element_clone_callee(
            s->variants.front().fields.front(), analysis, origin_of, seen, in_implicit_loop);
    }
    if (s->is_box() && !s->fields.empty()) {
        return find_init_element_clone_callee(s->fields.front(), analysis, origin_of, seen, in_implicit_loop);
    }
    if (const auto cit = analysis.element_clone_methods.find(s);
        cit != analysis.element_clone_methods.end()) {
        if (const Function* origin = origin_of(cit->second); origin && origin->is_init) {
            return {origin, in_implicit_loop};
        }
    }
    return {};
}

void enforce_expr_and_stmt_safety_class(
    const Program& program,
    const std::vector<Statement>* stmts, const Expr* single_expr, const Statement* single_stmt,
    char cls, bool is_test, bool cur_is_init, bool cur_is_main,
    const std::set<std::string>& init_fns,
    const detail::Analysis* analysis,
    const std::unordered_map<const Function*, const Function*>& method_origins,
    std::vector<std::pair<std::string, Position>>& callees_out) {
    if (cls != 'B' && cls != 'C') return;
    auto origin_of = [&](const Function* f) -> const Function* {
        if (!f) return nullptr;
        const auto it = method_origins.find(f);
        return it == method_origins.end() ? f : it->second;
    };

    std::vector<std::pair<std::string, std::string>> bounded_seq_loops;
    std::function<void(const Expr&, bool, bool, bool, bool)> walk_expr;
    std::function<void(const Statement&, bool, bool, bool, bool)> walk_stmt;
    std::function<void(const std::vector<Statement>&, bool, bool, bool, bool)> walk_stmts;

    walk_expr = [&](const Expr& e, bool has_plaintext_allow, bool in_loop, bool expr_init, bool expr_main) {
        if (cls == 'C' && e.is_unsafe && !hal_approved_of_pos(program, e.pos)) {
            throw Diagnostic{e.pos, "E_TYPE", "unsafe block is forbidden in IEC 62304 Class C"};
        }
        if (!is_test) {
            if (e.kind == Expr::Kind::Call && e.text == "panic") {
                throw Diagnostic{
                    e.pos, "E_PROFILE",
                    "explicit `panic` is forbidden in IEC 62304 Class " + std::string(1, cls) + " [CL-13]"};
            }
            if (const auto net_name = plaintext_net_callee_name(e, program, analysis, origin_of)) {
                if (cls == 'C') {
                    throw Diagnostic{
                        e.pos, "E_PHI",
                        "plaintext network primitive `" + *net_name + "` is forbidden in IEC 62304 Class C [CL-49]"};
                }
                if (!has_plaintext_allow) {
                    throw Diagnostic{
                        e.pos, "E_PHI",
                        "plaintext network primitive `" + *net_name +
                            "` requires an enclosing #[allow(plaintext, risk = \"...\", phi = \"...\", reason = \"...\")] in IEC 62304 Class B [CL-49]"};
                }
            }
            if (e.kind == Expr::Kind::Method && (e.text == "unwrap" || e.text == "expect")) {
                throw Diagnostic{
                    e.pos, "E_PROFILE",
                    "`." + e.text + "()` is forbidden in IEC 62304 Class " + std::string(1, cls) + " [CL-13]"};
            }
            if (cls == 'C') {
                if (analysis && e.kind == Expr::Kind::Index && e.args.size() == 2 &&
                    e.args[1].kind != Expr::Kind::Range &&
                    !is_statically_bounded_class_c_index(e, *analysis, bounded_seq_loops)) {
                    throw Diagnostic{
                        e.pos, "E_PROFILE",
                        "unchecked runtime indexing is forbidden in IEC 62304 Class C; use `.get(i)` or a statically bounded `[T; N]` index [CL-18]"};
                }
                if (is_task_concurrency_expr(e, analysis)) {
                    throw Diagnostic{e.pos, "E_PROFILE",
                                     "`task`/concurrency is forbidden in IEC 62304 Class C [CL-13]"};
                }
                if (!expr_init && is_dynamic_alloc_expr(e, analysis)) {
                    throw Diagnostic{
                        e.pos, "E_PROFILE",
                        "dynamic allocation (`" + (e.text.empty() ? std::string("alloc") : e.text) +
                            "`) is only permitted inside #[init] functions in IEC 62304 Class C [CL-13]"};
                }
                if (e.kind == Expr::Kind::Call || e.kind == Expr::Kind::Method || e.kind == Expr::Kind::Name) {
                    const Function* resolved_callee = nullptr;
                    bool init_clone_in_loop = false;
                    if (analysis) {
                        if (const auto it = analysis->exprs.find(&e); it != analysis->exprs.end()) {
                            resolved_callee = origin_of(it->second.callee);
                            if (e.kind == Expr::Kind::Name) {
                                if (resolved_callee && resolved_callee->is_init &&
                                    it->second.type.kind == Kind::FnPtr) {
                                    throw Diagnostic{
                                        e.pos, "E_PROFILE",
                                        "taking a function pointer to #[init] function `" + resolved_callee->name +
                                            "` is forbidden in IEC 62304 Class C [CL-13]"};
                                }
                                resolved_callee = nullptr;
                            } else if (!resolved_callee &&
                                       (it->second.method == Method::PhiClone ||
                                        it->second.method == Method::OptionClone ||
                                        it->second.method == Method::VecClone ||
                                        it->second.method == Method::BoxClone)) {
                                std::unordered_set<const detail::StructInfo*> seen;
                                const InitCloneHit hit =
                                    find_init_element_clone_callee(it->second.type, *analysis, origin_of, seen);
                                resolved_callee = hit.callee;
                                init_clone_in_loop = hit.in_implicit_loop;
                            }
                        }
                    }
                    const bool target_is_init =
                        e.kind != Expr::Kind::Name &&
                        ((resolved_callee && resolved_callee->is_init) ||
                         (!resolved_callee && e.kind == Expr::Kind::Call && init_fns.contains(e.text)));
                    if (target_is_init) {
                        const std::string& callee_label = resolved_callee ? resolved_callee->name : e.text;
                        if (in_loop || init_clone_in_loop) {
                            throw Diagnostic{
                                e.pos, "E_PROFILE",
                                "calling #[init] function `" + callee_label +
                                    "` inside a loop is forbidden in IEC 62304 Class C [CL-13]"};
                        }
                        if (!expr_init && !expr_main) {
                            throw Diagnostic{
                                e.pos, "E_PROFILE",
                                "calling #[init] function `" + callee_label +
                                    "` is only permitted from main or another #[init] function in IEC 62304 Class C [CL-13]"};
                        }
                    }
                    if (!e.text.empty()) callees_out.emplace_back(e.text, e.pos);
                }
                if (e.kind == Expr::Kind::Format && !expr_init) {
                    throw Diagnostic{
                        e.pos, "E_PROFILE",
                        "dynamic string formatting is only permitted inside #[init] functions in IEC 62304 Class C [CL-13]"};
                }
                if ((e.kind == Expr::Kind::While || e.kind == Expr::Kind::WhileLet || e.kind == Expr::Kind::Loop) &&
                    !e.loop_bound) {
                    throw Diagnostic{
                        e.pos, "E_PROFILE",
                        "unbounded loop is forbidden in IEC 62304 Class C; annotate with #[bounded(N)] [CL-13]"};
                }
                if (e.kind == Expr::Kind::For && !e.for_await && !e.loop_bound) {
                    auto has_static_bound = [&]() -> bool {
                        if (e.args.empty()) return false;
                        const Expr& iterable = e.args.front();
                        if (!analysis) {
                            if (iterable.kind == Expr::Kind::Array || iterable.kind == Expr::Kind::Repeat) return true;
                            if (iterable.kind == Expr::Kind::Range && iterable.args.size() == 2) {
                                auto is_int_lit = [](const Expr& x) {
                                    auto is_dec = [](const Expr& n) {
                                        return n.kind == Expr::Kind::Number && !n.text.empty() &&
                                               n.text.find('.') == std::string::npos;
                                    };
                                    return is_dec(x) ||
                                           (x.kind == Expr::Kind::Unary && x.text == "-" && !x.args.empty() &&
                                            is_dec(x.args.front()));
                                };
                                return is_int_lit(iterable.args[0]) && is_int_lit(iterable.args[1]);
                            }
                            return false;
                        }
                        const auto it = analysis->exprs.find(&iterable);
                        if (it == analysis->exprs.end()) return false;
                        if (it->second.type.kind == Kind::Array) return true;
                        if (iterable.kind == Expr::Kind::Range && it->second.type.kind == Kind::Range &&
                            iterable.args.size() == 2) {
                            const auto first_it = analysis->exprs.find(&iterable.args[0]);
                            const auto end_it = analysis->exprs.find(&iterable.args[1]);
                            return first_it != analysis->exprs.end() && first_it->second.i32_literal.has_value() &&
                                   end_it != analysis->exprs.end() && end_it->second.i32_literal.has_value();
                        }
                        return false;
                    };
                    if (!has_static_bound()) {
                        throw Diagnostic{
                            e.pos, "E_PROFILE",
                            "unbounded for loop is forbidden in IEC 62304 Class C; annotate with #[bounded(N)] [CL-13]"};
                    }
                }
            }
        }
        const bool is_closure = e.kind == Expr::Kind::Closure ||
                                e.kind == Expr::Kind::MoveClosure ||
                                e.kind == Expr::Kind::AsyncMove;
        const bool is_closure_body = is_closure || e.closure_invocation;
        const bool is_loop = e.kind == Expr::Kind::While || e.kind == Expr::Kind::WhileLet ||
                             e.kind == Expr::Kind::For || e.kind == Expr::Kind::Loop;
        std::optional<std::pair<std::string, std::string>> pushed_seq_loop;
        if (cls == 'C' && analysis && e.kind == Expr::Kind::For && !e.for_await &&
            e.args.size() >= 2 && e.arms.size() == 1 && e.arms[0].patterns.size() == 1 &&
            e.arms[0].patterns[0].kind == Pattern::Kind::Binding) {
            const Expr& iter = e.args[0];
            if (iter.kind == Expr::Kind::Range && iter.text == ".." && !iter.range_open_start &&
                iter.args.size() == 2) {
                const auto lo_it = analysis->exprs.find(&iter.args[0]);
                const bool zero_lo =
                    (lo_it != analysis->exprs.end() && lo_it->second.i32_literal == 0) ||
                    (iter.args[0].kind == Expr::Kind::Number && iter.args[0].text == "0");
                const Expr& hi = iter.args[1];
                if (zero_lo && hi.kind == Expr::Kind::Method && hi.text == "len" &&
                    hi.args.size() == 1 && hi.args[0].kind == Expr::Kind::Name) {
                    const auto seq_it = analysis->exprs.find(&hi.args[0]);
                    if (seq_it != analysis->exprs.end()) {
                        const Kind sk = seq_it->second.type.referent().kind;
                        const std::string& iv = e.arms[0].patterns[0].path;
                        const std::string& sv = hi.args[0].text;
                        if ((sk == Kind::Slice || sk == Kind::Array) &&
                            body_preserves_seq_and_idx(e.args[1], iv, sv)) {
                            pushed_seq_loop = std::pair<std::string, std::string>{iv, sv};
                        }
                    }
                }
            }
        }
        std::vector<std::pair<std::string, std::string>> saved_seq_loops;
        if (is_closure) {
            saved_seq_loops.swap(bounded_seq_loops);
        }
        for (std::size_t ai = 0; ai < e.args.size(); ++ai) {
            bool arg_in_loop = in_loop;
            if (e.kind == Expr::Kind::For) arg_in_loop = (ai == 1) ? true : in_loop;
            else if (is_loop) arg_in_loop = true;
            else if (is_closure) arg_in_loop = false;
            const bool active_push = (ai == 1 && pushed_seq_loop.has_value());
            if (active_push) bounded_seq_loops.push_back(*pushed_seq_loop);
            walk_expr(e.args[ai], has_plaintext_allow, arg_in_loop,
                      is_closure ? false : expr_init, is_closure ? false : expr_main);
            if (active_push) bounded_seq_loops.pop_back();
        }
        const std::vector<Statement>* body_stmts = &e.body;
        if (is_closure_body && analysis) {
            if (const auto it = analysis->exprs.find(&e); it != analysis->exprs.end() && it->second.closure) {
                body_stmts = &it->second.closure->body.body;
            }
        }
        std::vector<std::pair<std::string, std::string>> saved_body_loops;
        if (is_closure_body && !is_closure) {
            saved_body_loops.swap(bounded_seq_loops);
        }
        walk_stmts(*body_stmts, has_plaintext_allow, is_closure_body ? false : (is_loop ? true : in_loop),
                   is_closure_body ? false : expr_init, is_closure_body ? false : expr_main);
        if (is_closure_body && !is_closure) {
            bounded_seq_loops.swap(saved_body_loops);
        }
        if (is_closure) {
            bounded_seq_loops.swap(saved_seq_loops);
        }
    };

    walk_stmt = [&](const Statement& st, bool parent_plaintext_allow, bool in_loop, bool st_init, bool st_main) {
        bool stmt_allow = parent_plaintext_allow;
        if (st.plaintext_allow) {
            const auto& a = *st.plaintext_allow;
            if (cls == 'C') {
                throw Diagnostic{a.pos, "E_PHI",
                                 "plaintext network allowance is forbidden in IEC 62304 Class C [CL-49]"};
            }
            if (cls == 'B' && (!a.has_reason || a.reason.find_first_not_of(" \t\r\n") == std::string::npos)) {
                throw Diagnostic{
                    a.pos, "E_TYPE",
                    "IEC 62304 Class B requires a non-empty reason = \"...\" on #[allow(plaintext)]"};
            }
            stmt_allow = true;
        }
        for (const auto& v : st.values) walk_expr(v, stmt_allow, in_loop, st_init, st_main);
        if (st.function) {
            std::vector<std::pair<std::string, Position>> local_callees;
            enforce_function_safety_class(program, *st.function, cls, init_fns, false, analysis, method_origins,
                                          local_callees);
            for (const auto& lc : local_callees) callees_out.push_back(lc);
        }
    };

    walk_stmts = [&](const std::vector<Statement>& list, bool parent_plaintext_allow, bool in_loop,
                     bool st_init, bool st_main) {
        for (const auto& st : list) walk_stmt(st, parent_plaintext_allow, in_loop, st_init, st_main);
    };

    if (single_expr) walk_expr(*single_expr, false, false, false, false);
    if (single_stmt) walk_stmt(*single_stmt, false, false, cur_is_init, cur_is_main);
    if (stmts) walk_stmts(*stmts, false, false, cur_is_init, cur_is_main);
}

void enforce_statement_body_safety_class(
    const Program& program, const Statement& root_stmt, char cls, bool is_test, bool is_init, bool is_main,
    const std::set<std::string>& init_fns,
    const detail::Analysis* analysis,
    const std::unordered_map<const Function*, const Function*>& method_origins,
    std::vector<std::pair<std::string, Position>>& callees_out) {
    enforce_expr_and_stmt_safety_class(program, nullptr, nullptr, &root_stmt, cls, is_test, is_init, is_main,
                                       init_fns, analysis, method_origins, callees_out);
}

void enforce_function_safety_class(
    const Program& program, const Function& fn, char cls,
    const std::set<std::string>& init_fns,
    bool in_destructor,
    const detail::Analysis* analysis,
    const std::unordered_map<const Function*, const Function*>& method_origins,
    std::vector<std::pair<std::string, Position>>& callees_out) {
    if (cls != 'B' && cls != 'C') return;
    const bool fn_is_main = analysis ? (&fn == analysis->main) : (fn.name == "main");

    // Class B/C: exported non-test functions must carry #[req("...")] traceability.
    if (!in_destructor && !fn.is_test && !fn.is_test_only && fn.exported && fn.name != "main" &&
        fn.trace.requirements.empty()) {
        throw Diagnostic{
            fn.pos, "E_PROFILE",
            "IEC 62304 Class " + std::string(1, cls) + " requires #[req(\"...\")] on exported function `" +
                fn.name + "` [CL-13]"};
    }

    // Class C: async functions and bare f64/f32 public boundaries are forbidden.
    if (cls == 'C' && !fn.is_test && !fn.is_test_only && !in_destructor) {
        if (fn.is_async) {
            throw Diagnostic{fn.pos, "E_PROFILE", "async fn is forbidden in IEC 62304 Class C [CL-13]"};
        }
        if (fn.exported) {
            const detail::Signature* sig = nullptr;
            if (analysis) {
                if (const auto sit = analysis->signatures.find(&fn); sit != analysis->signatures.end()) {
                    sig = &sit->second;
                }
            }
            for (std::size_t i = 0; i < fn.params.size(); ++i) {
                const auto& p = fn.params[i];
                const bool bad_analyzed = sig && i < sig->params.size() && contains_bare_float(sig->params[i]);
                const bool bad_syntax = (!sig || fn.type_parameter.has_value()) && is_bare_float_type(p.type);
                if (bad_analyzed || bad_syntax) {
                    throw Diagnostic{
                        p.type.pos, "E_PROFILE",
                        "bare `" + p.type.name +
                            "` cannot cross an exported Class C boundary; use a range type or quantity [CL-13]"};
                }
            }
            const bool bad_ret_analyzed = sig && contains_bare_float(sig->result);
            const bool bad_ret_syntax = (!sig || fn.type_parameter.has_value()) && is_bare_float_type(fn.result);
            if (bad_ret_analyzed || bad_ret_syntax) {
                throw Diagnostic{
                    fn.result.pos, "E_PROFILE",
                    "bare `" + fn.result.name +
                        "` cannot cross an exported Class C boundary; use a range type or quantity [CL-13]"};
            }
        }
    }

    for (const auto& c : fn.contracts) {
        enforce_expr_and_stmt_safety_class(program, nullptr, &c.predicate, nullptr, cls,
                                           fn.is_test || fn.is_test_only, false, false,
                                           init_fns, analysis, method_origins, callees_out);
    }
    for (const auto& def : fn.defaults) {
        if (def) {
            std::vector<std::pair<std::string, Position>> def_callees;
            enforce_function_safety_class(program, *def, cls, init_fns, false, analysis, method_origins, def_callees);
            for (const auto& dc : def_callees) callees_out.push_back(dc);
        }
    }
    enforce_expr_and_stmt_safety_class(program, &fn.body, nullptr, nullptr, cls,
                                       fn.is_test || fn.is_test_only, fn.is_init, fn_is_main,
                                       init_fns, analysis, method_origins, callees_out);
}

void enforce_class_c_recursion(
    const Program& program,
    const detail::Analysis* analysis,
    const detail::Callers& callers,
    const std::unordered_map<const Function*, const Function*>& method_origins,
    const std::function<char(const Position&)>& safety_class_of,
    const detail::Callers* extra_callees = nullptr) {
    auto origin_of = [&](const Function* f) -> const Function* {
        if (!f) return nullptr;
        const auto it = method_origins.find(f);
        return it == method_origins.end() ? f : it->second;
    };
    std::unordered_set<const Function*> test_only_destructors;
    for (const auto& st : program.structures) {
        if (st.destructor && st.is_test_only) test_only_destructors.insert(&*st.destructor);
    }
    auto is_skipped = [&](const Function* f) {
        return !f || f->is_test || f->is_test_only || test_only_destructors.contains(f);
    };
    std::vector<const Function*> class_c_roots;
    auto add_if_class_c = [&](const Function* raw) {
        const Function* f = origin_of(raw);
        if (is_skipped(f)) return;
        if (safety_class_of(f->pos) == 'C') class_c_roots.push_back(f);
    };
    for (const auto& fn : program.functions) add_if_class_c(&fn);
    for (const auto& st : program.structures) {
        if (st.destructor) add_if_class_c(&*st.destructor);
    }
    if (analysis) {
        for (const auto* lf : analysis->local_functions) add_if_class_c(lf);
        for (const auto& cl : analysis->closures) {
            if (cl) add_if_class_c(&cl->body);
        }
        for (const auto& inst : analysis->method_instances) {
            if (inst) add_if_class_c(&inst->body);
        }
    }
    if (class_c_roots.empty()) return;
    std::unordered_map<const Function*, std::vector<const Function*>> callees_map;
    for (const auto& [raw_callee, raw_callers] : callers) {
        const Function* callee = origin_of(raw_callee);
        if (is_skipped(callee)) continue;
        for (const auto* raw_caller : raw_callers) {
            const Function* caller = origin_of(raw_caller);
            if (is_skipped(caller)) continue;
            callees_map[caller].push_back(callee);
        }
    }
    if (extra_callees) {
        for (const auto& [raw_caller, raw_callees] : *extra_callees) {
            const Function* caller = origin_of(raw_caller);
            if (is_skipped(caller)) continue;
            for (const auto* raw_callee : raw_callees) {
                const Function* callee = origin_of(raw_callee);
                if (is_skipped(callee)) continue;
                callees_map[caller].push_back(callee);
            }
        }
    }
    std::unordered_map<const Function*, int> state;
    std::function<void(const Function*)> dfs = [&](const Function* node) {
        state[node] = 1;
        if (const auto it = callees_map.find(node); it != callees_map.end()) {
            for (const Function* callee : it->second) {
                const int st = state[callee];
                if (st == 1) {
                    throw Diagnostic{
                        node->pos, "E_PROFILE",
                        "recursion (`" + node->name + "` -> `" + callee->name +
                            "`) is forbidden in IEC 62304 Class C [CL-13]"};
                }
                if (st == 0) dfs(callee);
            }
        }
        state[node] = 2;
    };
    for (const Function* root : class_c_roots) {
        if (state[root] == 0) dfs(root);
    }
}

} // namespace

// 생성 시 모듈을 Library 모드로 검사하고, 콘솔은 비동기 <repl> 함수로 등록한다.
struct ReplSession::Impl {
    Program module;
    detail::Analysis analysis;
    Function console;
    Checker checker;
    coop::Scheduler scheduler;
    std::ostream& audit;
    ReplBackend backend;
    std::unique_ptr<ReplInterpreter> ast_interpreter;
    std::unique_ptr<mir::MirReplInterpreter> mir_interpreter;
    detail::CellBindings bindings;
    std::vector<std::string> binding_order;
    std::size_t module_markers = 0;

    Impl(Program program, std::istream& in, std::ostream& out, std::ostream& errors, ReplBackend mode)
        : module(std::move(program)), checker(module, analysis), scheduler(RunOptions{}), audit(errors),
          backend(mode) {
        if (backend == ReplBackend::Mir) {
            mir_interpreter = std::make_unique<mir::MirReplInterpreter>(in, out, errors);
        } else {
            ast_interpreter = std::make_unique<ReplInterpreter>(analysis, in, out, errors, scheduler, true);
        }
        enforce_pre_typecheck_profile_bans(module, std::nullopt);
        detail::Callers callers;
        checker.check_module(ModuleCheck::Library, &callers);
        detail::enforce_safety_class(module, &analysis, &callers, std::nullopt);
        module_markers = analysis.local_structures.size();
        console.name = "<repl>";
        console.is_async = true;
        analysis.signatures.emplace(&console, detail::Signature{{}, void_type()});
    }

    void clear_bindings() {
        if (ast_interpreter) ast_interpreter->clear_values();
        if (mir_interpreter) mir_interpreter->clear_values();
        bindings = {};
        binding_order.clear();
    }
};

ReplSession::ReplSession(Program module, std::istream& in, std::ostream& out, std::ostream& audit,
                         ReplBackend backend)
    : impl_(std::make_unique<Impl>(std::move(module), in, out, audit, backend)) {}
ReplSession::~ReplSession() = default;

std::string ReplSession::submit(std::string_view source, bool type_only) {
    Impl& s = *impl_;
    const Statement cell = parse_repl_cell(source);
    if (type_only && cell.kind != Statement::Kind::Tail && cell.kind != Statement::Kind::Expression)
        fail(cell.pos, "E_TYPE", "expected an expression after :type");
    CellMetadata metadata{s.analysis, cell, s.bindings, s.module_markers};
    const std::size_t prev_closures = s.analysis.closures.size();
    const std::size_t prev_instances = s.analysis.method_instances.size();
    const std::size_t prev_types = s.analysis.types.size();
    const std::size_t prev_local_functions = s.analysis.local_functions.size();
    const std::size_t prev_impl_assoc_bindings = s.analysis.impl_assoc_bindings.size();
    const bool prev_live_io = s.analysis.live_io;
    const auto prev_effectful_functions = s.analysis.effectful_functions;
    const auto prev_impl_methods = s.analysis.impl_methods;
    const auto prev_concept_impls = s.analysis.concept_impls;
    const auto prev_element_clone_methods = s.analysis.element_clone_methods;
    std::unordered_map<detail::StructInfo*, detail::StructInfo> saved_structs;
    auto snapshot_table = [&](auto& table) {
        for (auto& entry : table) saved_structs.emplace(&entry.second.info, entry.second.info);
    };
    for (auto& [_, info] : s.analysis.structures) saved_structs.emplace(&info, info);
    for (auto& [_, instances] : s.analysis.structure_instances) {
        for (auto& entry : instances) saved_structs.emplace(&entry.second, entry.second);
    }
    snapshot_table(s.analysis.explicit_results);
    snapshot_table(s.analysis.options);
    snapshot_table(s.analysis.arcs);
    snapshot_table(s.analysis.boxes);
    snapshot_table(s.analysis.mutexes);
    snapshot_table(s.analysis.mutex_guards);
    snapshot_table(s.analysis.rwlocks);
    snapshot_table(s.analysis.rwlock_read_guards);
    snapshot_table(s.analysis.rwlock_write_guards);
    snapshot_table(s.analysis.tuples);
    snapshot_table(s.analysis.vectors);
    std::unordered_set<const Function*> pre_existing_inferred;
    for (auto& [fn, entry] : s.analysis.inferred_results) {
        pre_existing_inferred.insert(fn);
        saved_structs.emplace(&entry.info, entry.info);
    }
    for (auto& local : s.analysis.local_structures) {
        if (local) saved_structs.emplace(&local->info, local->info);
    }
    bool committed = false;
    struct ReplCellRollback {
        detail::Analysis& analysis;
        Checker& checker;
        CellMetadata& metadata;
        const Statement& cell;
        std::size_t prev_closures;
        std::size_t prev_instances;
        std::size_t prev_types;
        std::size_t prev_local_functions;
        std::size_t prev_impl_assoc_bindings;
        bool prev_live_io;
        const std::set<std::pair<std::uint32_t, std::string>>& prev_effectful_functions;
        const std::unordered_map<const detail::StructInfo*, std::vector<const Function*>>& prev_impl_methods;
        const std::map<std::pair<std::string, const detail::StructInfo*>, const ImplDecl*>& prev_concept_impls;
        const std::unordered_map<const detail::StructInfo*, const Function*>& prev_element_clone_methods;
        const std::unordered_map<detail::StructInfo*, detail::StructInfo>& saved_structs;
        const std::unordered_set<const Function*>& pre_existing_inferred;
        bool& committed;
        ~ReplCellRollback() {
            checker.forget_statement(cell);
            if (committed) return;
            for (std::size_t i = prev_instances; i < analysis.method_instances.size(); ++i) {
                if (const auto& inst = analysis.method_instances[i]) {
                    analysis.method_instance_cache.erase(detail::MethodSpecKey{inst->origin, inst->key});
                    if (const auto cit = analysis.method_instance_counts.find(inst->origin);
                        cit != analysis.method_instance_counts.end()) {
                        if (cit->second <= 1) analysis.method_instance_counts.erase(cit);
                        else --cit->second;
                    }
                    checker.forget_function(inst->body);
                    metadata.erase_function(inst->body);
                    analysis.concept_impl_methods.erase(&inst->body);
                    analysis.impl_method_decl.erase(&inst->body);
                }
            }
            for (std::size_t i = prev_closures; i < analysis.closures.size(); ++i) {
                if (const auto& cl = analysis.closures[i]) {
                    checker.forget_function(cl->body);
                    analysis.passed_callbacks.erase(cl.get());
                    metadata.erase_function(cl->body);
                    analysis.concept_impl_methods.erase(&cl->body);
                    analysis.impl_method_decl.erase(&cl->body);
                }
            }
            auto erase_new_layouts = [&](auto& table) {
                std::erase_if(table, [&](const auto& entry) {
                    return !saved_structs.contains(const_cast<detail::StructInfo*>(&entry.second.info));
                });
            };
            erase_new_layouts(analysis.explicit_results);
            erase_new_layouts(analysis.options);
            erase_new_layouts(analysis.arcs);
            erase_new_layouts(analysis.boxes);
            erase_new_layouts(analysis.mutexes);
            erase_new_layouts(analysis.mutex_guards);
            erase_new_layouts(analysis.rwlocks);
            erase_new_layouts(analysis.rwlock_read_guards);
            erase_new_layouts(analysis.rwlock_write_guards);
            erase_new_layouts(analysis.tuples);
            erase_new_layouts(analysis.vectors);
            std::erase_if(analysis.structures, [&](const auto& entry) {
                return !saved_structs.contains(const_cast<detail::StructInfo*>(&entry.second));
            });
            for (auto& [_, instances] : analysis.structure_instances) {
                std::erase_if(instances, [&](const auto& entry) {
                    return !saved_structs.contains(const_cast<detail::StructInfo*>(&entry.second));
                });
            }
            std::erase_if(analysis.inferred_results, [&](const auto& entry) {
                return !pre_existing_inferred.contains(entry.first);
            });
            for (const auto& [ptr, saved] : saved_structs) *ptr = saved;
            analysis.live_io = prev_live_io;
            analysis.effectful_functions = prev_effectful_functions;
            analysis.impl_methods = prev_impl_methods;
            analysis.concept_impls = prev_concept_impls;
            analysis.element_clone_methods = prev_element_clone_methods;
            analysis.method_instances.resize(prev_instances);
            analysis.types.truncate(prev_types);
            analysis.closures.resize(prev_closures);
            analysis.local_functions.resize(prev_local_functions);
            analysis.impl_assoc_bindings.resize(prev_impl_assoc_bindings);
        }
    } rollback{s.analysis, s.checker, metadata, cell, prev_closures, prev_instances, prev_types, prev_local_functions,
               prev_impl_assoc_bindings, prev_live_io, prev_effectful_functions, prev_impl_methods,
               prev_concept_impls, prev_element_clone_methods, saved_structs, pre_existing_inferred, committed};
    const char eff = safety_class_of_pos(s.module, cell.pos, std::nullopt);
    enforce_pre_typecheck_profile_bans_stmt(s.module, std::nullopt, cell, eff);
    auto types = s.bindings.types;
    const auto type = s.checker.check_cell(cell, types, s.console);
    auto moves = check_cell_moves(cell, s.bindings.moves, s.checker.move_queries());
    detail::enforce_repl_cell_safety_class(s.module, s.analysis, cell, &s.checker.callers(), nullptr, prev_closures,
                                           prev_instances);
    if (!type_only && s.backend == ReplBackend::Ast) detail::check_ast_repl_cell_supported(s.analysis, cell);
    committed = true;
    if (type_only) return type_text(type);

    std::string result;
    try {
        if (s.backend == ReplBackend::Mir) {
            std::vector<Parameter> params;
            detail::Signature sig{{}, cell.kind == Statement::Kind::Tail ? type : void_type()};
            params.reserve(s.binding_order.size());
            sig.params.reserve(s.binding_order.size());
            for (const std::string& name : s.binding_order) {
                params.push_back(Parameter{cell.pos, name, {}});
                sig.params.push_back(s.bindings.types.locals.at(name));
            }
            result = s.mir_interpreter->run_cell(s.module, s.analysis, cell, params, sig, type);
        } else {
            s.scheduler.run(s.ast_interpreter->run_cell(cell, result), cell.pos, s.scheduler.now());
        }
    } catch (const Diagnostic&) {
        // 이중 패닉은 루트가 재개되기 전에 모든 태스크를 멈출 수 있다. 그
        // 남은 등록은 언어의 정지 규칙에 따라 버려진다.
        if (s.ast_interpreter) s.ast_interpreter->abandon_after_panic();
        s.clear_bindings();
        throw;
    }
    s.bindings.types = std::move(types);
    s.bindings.moves = std::move(moves);
    if (cell.kind == Statement::Kind::Let) {
        s.binding_order.push_back(cell.name);
        return cell.name + " : " + type_text(type);
    }
    if (cell.kind == Statement::Kind::LetElse) {
        const auto entry = s.analysis.patterns.find(&cell.patterns.front());
        if (entry != s.analysis.patterns.end()) for (const auto& b : entry->second.bindings) {
            s.binding_order.push_back(b.name);
            if (!result.empty()) result += ", ";
            result += b.name + " : " + type_text(b.type);
        }
    }
    return result;
}

std::string ReplSession::ownership(std::string_view name) const {
    return detail::binding_ownership(impl_->bindings, name);
}

std::string detail::binding_ownership(const CellBindings& bindings, std::string_view name) {
    const std::string key(name);
    const auto* type = bindings.types.find(key);
    if (!type) fail({}, "E_NAME", "unknown binding");
    const auto& paths = bindings.moves.at(key);
    const char* status = paths.contains(std::vector<std::string>{}) ? "moved" :
                         !paths.empty() ? "partially moved" : is_owned(*type) ? "owned" : "copy";
    return key + " : " + type_text(*type) + " (" + status + ")";
}

void ReplSession::set_trace(bool enabled) {
    if (impl_->mir_interpreter) {
        impl_->mir_interpreter->set_trace(enabled);
    } else {
        impl_->scheduler.set_trace(enabled ? &impl_->audit : nullptr);
    }
}

void ReplSession::close() {
    Impl& s = *impl_;
    if (s.mir_interpreter) {
        s.bindings = {};
        s.binding_order.clear();
        s.mir_interpreter->close_cell_scope();
        return;
    }
    s.clear_bindings(); // 등록은 비워질 때까지 모든 살아 있는 소유 값을 유지한다.
    if (s.ast_interpreter->has_registrations())
        s.scheduler.run(s.ast_interpreter->close_cell_scope(), {}, s.scheduler.now());
}

// 시드 함수와, 그중 하나를 전이적으로 호출할 수 있는 모든 함수이다.
detail::FunctionSet detail::reaching_callers(const Callers& callers, const FunctionSet& seeds) {
    FunctionSet result = seeds;
    std::vector<const Function*> pending(seeds.begin(), seeds.end());
    while (!pending.empty()) {
        const Function* callee = pending.back();
        pending.pop_back();
        const auto it = callers.find(callee);
        if (it == callers.end()) continue;
        for (const Function* caller : it->second) {
            if (result.insert(caller).second) pending.push_back(caller);
        }
    }
    return result;
}

detail::BuiltinEnum::BuiltinEnum(std::string name, std::vector<std::pair<std::string, std::vector<Type>>> members,
                                 std::optional<ResultMeta::Mode> result_mode) {
    decl.name = std::move(name);
    decl.exported = true;
    auto& variants = decl.variants.emplace();
    variants.reserve(members.size());
    for (auto& [member, fields] : members) {
        EnumVariant& variant = variants.emplace_back();
        variant.name.name = member;
        variant.form = fields.empty() ? VariantForm::Unit : VariantForm::Tuple;
        variant.fields.resize(fields.size());
        const auto tag = static_cast<std::int32_t>(info.variants.size());
        info.variant_indices.emplace(member, tag);
        VariantInfo& layout = info.variants.emplace_back();
        layout.decl = &variant;
        layout.tag = tag;
        layout.fields = std::move(fields);
        for (const auto& field : layout.fields)
            if (field.structure) info.depth = std::max(info.depth, field.structure->depth + 1);
    }
    info.decl = &decl;
    info.state = StructInfo::State::Ready;
    if (result_mode) info.meta = ResultMeta{*result_mode};
}

detail::Type detail::checked_error_type() {
    const Type coordinate = simple_type(Kind::Int64);
    static const BuiltinEnum error("Error", {{"OutOfRange", {coordinate, coordinate, coordinate}}});
    return struct_type(error.info);
}

detail::Type detail::parse_error_type() {
    static const BuiltinEnum error("ParseError", {{"InvalidScalar", {}}, {"OutOfRange", {}}});
    return struct_type(error.info);
}

detail::Type detail::lock_error_type() {
    static const BuiltinEnum error("LockError", {{"Poisoned", {}}, {"WouldBlock", {}}});
    return struct_type(error.info);
}

detail::Type detail::checked_result_type(bool has_byte) {
    static const BuiltinEnum unit("Result<void>", {{"Ok", {}}, {"Err", {checked_error_type()}}}, ResultMeta::Mode::Concrete);
    static const BuiltinEnum byte("Result<u8>", {{"Ok", {simple_type(Kind::UInt8)}}, {"Err", {checked_error_type()}}},
                                  ResultMeta::Mode::Concrete);
    return struct_type(has_byte ? byte.info : unit.info);
}

bool detail::is_checked_result(const Type& type) {
    const Type& r = type.referent();
    return r.kind == Kind::Struct && r.structure->is_result();
}

bool detail::is_option(const Type& type) {
    const Type& r = type.referent();
    return r.kind == Kind::Struct && r.structure->is_option();
}

bool detail::is_unit_enum(const Type& type) {
    const Type& r = type.referent();
    return r.kind == Kind::Struct && !r.structure->variants.empty() &&
        !is_option(r) && !is_checked_result(r) &&
        std::ranges::all_of(r.structure->variants, [](const VariantInfo& v) { return v.fields.empty(); });
}

const detail::Type& detail::option_payload(const StructInfo& option) {
    return option.variants.front().fields.front();
}

bool detail::is_unit_result(const Type& type) {
    const Type& r = type.referent();
    return is_checked_result(r) && r.structure->is_concrete_result() &&
        r.structure->variants.front().fields.empty();
}

bool detail::is_main_result(const Type& type) {
    const Type& r = type.referent();
    return r.kind == Kind::Struct && r.structure == checked_result_type(false).structure;
}

const detail::Type& detail::result_success_type(const StructInfo& result) {
    static const Type unit;
    const auto& fields = result.variants.front().fields;
    return fields.empty() ? unit : fields.front();
}

const detail::Type& detail::result_error_type(const StructInfo& result) {
    return result.variants.at(1).fields.front();
}

std::size_t detail::GenericEnumHash::operator()(const GenericEnumKey& key) const {
    std::size_t hash = std::hash<std::string>{}(key.payload_type);
    for (const void* identity : std::array<const void*, 4>{key.payload_nominal, key.payload_frame,
                                                            key.payload_target, key.error_nominal})
        hash = hash * 31 + std::hash<const void*>{}(identity);
    return hash;
}

std::size_t detail::TupleHash::operator()(const std::vector<GenericEnumKey>& key) const {
    std::size_t hash = key.size();
    for (const auto& field : key) hash = hash * 31 + GenericEnumHash{}(field);
    return hash;
}

detail::Analysis detail::analyze(const Program& program, bool require_main, Callers* callers, Effects* effects,
                                 const MarkerIdentities* markers, std::optional<char> safety_class) {
    enforce_pre_typecheck_profile_bans(program, safety_class);
    Analysis analysis;
    Callers local_callers;
    Callers* effective_callers = callers ? callers : &local_callers;
    Checker(program, analysis, markers).check_module(require_main ? ModuleCheck::Program : ModuleCheck::Library,
                                                     effective_callers, nullptr, 1, effects);
    enforce_safety_class(program, &analysis, effective_callers, safety_class);
    return analysis;
}

detail::Analysis detail::analyze_repl_cell(const Program& program, const Effects& effects, const Function& cell,
                                          CellBindings& staged, FunctionSet* required_pure, const MarkerIdentities* markers,
                                          const Analysis* compiled_cell) {
    Analysis analysis;
    Checker checker(program, analysis, markers, compiled_cell);
    checker.prepare_cell_signatures();
    auto& signature = analysis.signatures.emplace(&cell, Signature{{}, void_type()}).first->second;
    for (const auto& param : cell.params) signature.params.push_back(staged.types.locals.at(param.name));
    const auto& statement = cell.body.front();
    const char eff = safety_class_of_pos(program, statement.pos, std::nullopt);
    enforce_pre_typecheck_profile_bans_stmt(program, std::nullopt, statement, eff);
    const Type result = checker.check_cell(statement, staged.types, cell, &effects);
    if (statement.kind != Statement::Kind::Let) signature.result = result;
    staged.moves = check_cell_moves(statement, staged.moves, checker.move_queries());
    enforce_repl_cell_safety_class(program, analysis, statement, &checker.callers(), &effects.callees);
    if (required_pure) *required_pure = checker.required_pure(effects);
    return analysis;
}

std::vector<const Expr*> detail::cell_expressions(const Statement& cell, const Analysis& analysis) {
    std::vector<const Expr*> pending, result;
    std::unordered_set<const Expr*> visited;
    for (const Expr& value : cell.values) pending.push_back(&value);
    while (!pending.empty()) {
        const Expr* e = pending.back();
        pending.pop_back();
        if (!visited.insert(e).second) continue;
        if (const auto checked = analysis.exprs.find(e); checked != analysis.exprs.end()) {
            result.push_back(e);
            for (const auto& argument : checked->second.default_arguments)
                pending.push_back(&argument.second->default_expression());
        }
        for (const Expr& child : e->args) pending.push_back(&child);
        for (const Statement& st : e->body)
            for (const Expr& value : st.values) pending.push_back(&value);
    }
    return result;
}

void detail::collect_diagnostics(const Program& program, bool require_main, std::size_t limit,
                                 std::vector<Diagnostic>& diagnostics, bool doc_omissions,
                                 std::optional<char> safety_class) {
    Analysis analysis;
    try {
        if (!doc_omissions) enforce_pre_typecheck_profile_bans(program, safety_class);
        const auto mode = doc_omissions ? ModuleCheck::DocLibrary :
            require_main ? ModuleCheck::Program : ModuleCheck::Library;
        Callers callers;
        Checker(program, analysis).check_module(mode, &callers, &diagnostics, limit);
        if (!doc_omissions && diagnostics.empty()) {
            enforce_safety_class(program, &analysis, &callers, safety_class);
        }
    } catch (const Diagnostic& diagnostic) {
        // 선언 또는 모듈 전체의 효과 검사는 본문별로 복구할 수 없다.
        diagnostics.push_back(diagnostic);
    }
}

void detail::enforce_safety_class(const Program& program, const Analysis* analysis,
                                  const Callers* callers, std::optional<char> cli_cls) {
    auto safety_class_of = [&](const Position& pos) -> char {
        return safety_class_of_pos(program, pos, cli_cls);
    };

    const auto method_origins = collect_method_origins(analysis);

    const auto init_fns = collect_init_functions(program);
    if (analysis) {
        for (const auto& [_, info] : analysis->structures) {
            if (!info.decl || info.decl->is_test_only || !info.decl->exported ||
                safety_class_of(info.decl->pos) != 'C') continue;
            for (const auto& f : info.fields) {
                if (contains_bare_float(f)) {
                    throw Diagnostic{
                        info.decl->pos, "E_PROFILE",
                        "bare float cannot appear in exported Class C struct `" + info.decl->name + "` [CL-13]"};
                }
            }
            for (const auto& v : info.variants) {
                for (const auto& f : v.fields) {
                    if (contains_bare_float(f)) {
                        throw Diagnostic{
                            info.decl->pos, "E_PROFILE",
                            "bare float cannot appear in exported Class C type `" + info.decl->name + "` [CL-13]"};
                    }
                }
            }
        }
    }
    for (const auto& st : program.structures) {
        if (safety_class_of(st.pos) == 'C' && st.exported && !st.is_test_only) {
            for (const auto& fld : st.fields) {
                if (is_bare_float_type(fld.type)) {
                    throw Diagnostic{
                        fld.type.pos, "E_PROFILE",
                        "bare `" + fld.type.name +
                            "` cannot appear in exported Class C struct `" + st.name + "` [CL-13]"};
                }
            }
            if (st.variants) {
                for (const auto& var : *st.variants) {
                    for (const auto& fld : var.fields) {
                        if (is_bare_float_type(fld.type)) {
                            throw Diagnostic{
                                fld.type.pos, "E_PROFILE",
                                "bare `" + fld.type.name +
                                    "` cannot appear in exported Class C type `" + st.name + "` [CL-13]"};
                        }
                    }
                }
            }
        }
    }

    if (program.hal_approved && program.safety_class != 'C') {
        throw Diagnostic{program.hal_approved_pos, "E_PROFILE",
                         "#![hal_approved] is only valid on `#![safety_class(C)]` modules [CL-18]"};
    }
    for (const auto& lm : program.modules) {
        if (lm.hal_approved && lm.safety_class != 'C') {
            throw Diagnostic{lm.hal_approved_pos, "E_PROFILE",
                             "#![hal_approved] is only valid on `#![safety_class(C)]` modules [CL-18]"};
        }
    }
    std::map<std::string, std::vector<std::pair<std::string, Position>>> class_c_edges;
    std::map<std::string, Position> class_c_fns;
    auto record_fn = [&](const Function& fn, bool in_destructor) {
        const char eff = safety_class_of(fn.pos);
        std::vector<std::pair<std::string, Position>> callees;
        enforce_function_safety_class(program, fn, eff, init_fns, in_destructor, analysis, method_origins, callees);
        if (eff == 'C' && !fn.is_test && !fn.is_test_only) {
            class_c_fns.emplace(fn.name, fn.pos);
            class_c_edges[fn.name] = std::move(callees);
        }
    };
    for (const auto& fn : program.functions) record_fn(fn, false);
    for (const auto& st : program.structures) {
        if (st.destructor) record_fn(*st.destructor, true);
    }
    if (analysis) {
        std::unordered_set<const Function*> destructor_origins;
        std::unordered_set<const Function*> test_only_destructors;
        for (const auto& st : program.structures) {
            if (st.destructor) {
                destructor_origins.insert(&*st.destructor);
                if (st.is_test_only) test_only_destructors.insert(&*st.destructor);
            }
        }
        for (const auto& inst : analysis->method_instances) {
            if (!inst || !inst->origin || inst->origin->is_test || inst->origin->is_test_only ||
                test_only_destructors.contains(inst->origin)) {
                continue;
            }
            const char eff = safety_class_of(inst->body.pos);
            if (eff != 'B' && eff != 'C') continue;
            std::vector<std::pair<std::string, Position>> inst_callees;
            enforce_function_safety_class(program, inst->body, eff, init_fns,
                                          destructor_origins.contains(inst->origin), analysis, method_origins,
                                          inst_callees);
        }
    }

    if (callers) {
        enforce_class_c_recursion(program, analysis, *callers, method_origins, safety_class_of);
        if (analysis) enforce_class_c_static_boxing(program, *analysis, cli_cls);
        return;
    }

    // Class C syntax fallback when caller graph is unavailable (e.g., --doc-omissions).
    if (!class_c_fns.empty()) {
        std::map<std::string, std::set<std::string>> method_targets;
        for (const auto& fn : program.functions) {
            if (!fn.associated_type.empty() && class_c_fns.contains(fn.name)) {
                method_targets[fn.name].insert(fn.name);
            }
        }
        std::map<std::string, int> state;
        std::function<void(const std::string&)> dfs = [&](const std::string& name) {
            state[name] = 1;
            if (const auto it = class_c_edges.find(name); it != class_c_edges.end()) {
                for (const auto& [raw_callee, call_pos] : it->second) {
                    std::vector<std::string> targets;
                    if (class_c_fns.contains(raw_callee)) {
                        targets.push_back(raw_callee);
                    } else if (const auto sep = raw_callee.rfind("::"); sep != std::string::npos) {
                        const std::string short_name = raw_callee.substr(sep + 2);
                        if (class_c_fns.contains(short_name)) targets.push_back(short_name);
                    } else if (const auto mit = method_targets.find(raw_callee); mit != method_targets.end()) {
                        for (const auto& m : mit->second) targets.push_back(m);
                    }
                    for (const auto& callee : targets) {
                        const int st = state[callee];
                        if (st == 1) {
                            throw Diagnostic{
                                call_pos, "E_PROFILE",
                                "recursion (`" + name + "` -> `" + callee +
                                    "`) is forbidden in IEC 62304 Class C [CL-13]"};
                        }
                        if (st == 0) dfs(callee);
                    }
                }
            }
            state[name] = 2;
        };
        for (const auto& [name, _] : class_c_fns) {
            if (state[name] == 0) dfs(name);
        }
    }
    if (analysis) enforce_class_c_static_boxing(program, *analysis, cli_cls);
}

void detail::enforce_repl_cell_safety_class(const Program& program, const Analysis& analysis, const Statement& cell,
                                          const Callers* callers, const Callers* extra_callees,
                                          std::size_t prev_closures, std::size_t prev_instances) {
    const char eff = safety_class_of_pos(program, cell.pos, std::nullopt);
    if (eff != 'B' && eff != 'C') return;
    const auto method_origins = collect_method_origins(&analysis);
    const auto init_fns = collect_init_functions(program);
    std::vector<std::pair<std::string, Position>> callees;
    enforce_statement_body_safety_class(program, cell, eff, false, false, false, init_fns, &analysis, method_origins,
                                        callees);
    std::unordered_set<const Function*> destructor_origins;
    std::unordered_set<const Function*> test_only_destructors;
    for (const auto& st : program.structures) {
        if (st.destructor) {
            destructor_origins.insert(&*st.destructor);
            if (st.is_test_only) test_only_destructors.insert(&*st.destructor);
        }
    }
    for (std::size_t i = prev_instances; i < analysis.method_instances.size(); ++i) {
        const auto& inst = analysis.method_instances[i];
        if (!inst || !inst->origin || inst->origin->is_test || inst->origin->is_test_only ||
            test_only_destructors.contains(inst->origin)) {
            continue;
        }
        const char inst_cls = safety_class_of_pos(program, inst->body.pos, std::nullopt);
        if (inst_cls != 'B' && inst_cls != 'C') continue;
        enforce_function_safety_class(program, inst->body, inst_cls, init_fns,
                                      destructor_origins.contains(inst->origin), &analysis, method_origins,
                                      callees);
    }
    if (eff == 'C') {
        auto safety_class_of = [&](const Position& pos) -> char {
            return safety_class_of_pos(program, pos, std::nullopt);
        };
        if (callers) {
            enforce_class_c_recursion(program, &analysis, *callers, method_origins, safety_class_of, extra_callees);
        }
        StaticClassCBoxClassifier classifier(analysis);
        check_class_c_static_boxing_stmt(classifier, analysis, safety_class_of, cell, false);
        for (std::size_t i = prev_closures; i < analysis.closures.size(); ++i) {
            const auto& cl = analysis.closures[i];
            if (!cl) continue;
            check_class_c_static_boxing_function(classifier, analysis, safety_class_of, cl->body, false);
        }
        for (std::size_t i = prev_instances; i < analysis.method_instances.size(); ++i) {
            const auto& inst = analysis.method_instances[i];
            if (!inst || !inst->origin || inst->origin->is_test || inst->origin->is_test_only ||
                test_only_destructors.contains(inst->origin)) {
                continue;
            }
            check_class_c_static_boxing_function(classifier, analysis, safety_class_of, inst->body, true);
        }
    }
}

bool detail::analyze_document(const Program& program, Analysis& analysis) {
    try { Checker(program, analysis).check_module(ModuleCheck::Editor); }
    catch (const Diagnostic&) { return false; } // 잘못된 선언도 여전히 구문상의 위치를 가진다.
    return true;
}

std::string detail::type_spelling(const Type& type) {
    return type_text(type);
}

bool detail::is_protected_type(const Type& type) {
    return engine_detail::is_protected(type);
}

std::string detail::type_identity(const Type& type) {
    if (type.kind == Kind::IntVar || type.kind == Kind::FloatVar) {
        std::string id = std::string(type.kind == Kind::IntVar ? "int_var#" : "float_var#") +
            std::to_string(type.infer_var);
        if (type.quantity) id += "[" + unit_text(type.unit) + "]";
        return id;
    }
    if (type.kind == Kind::Phi && type.element) {
        return "Phi<" + type_identity(*type.element) + ">";
    }
    if (type.kind == Kind::Secret) {
        return "Secret<" + type_identity(secret_inner(type)) + ">";
    }
    if (type.kind == Kind::Ref) {
        if (type.is_str_ref()) return "str";
        if (type.is_cell_ref()) {
            return "&Cell<" + (type.referent().element ? type_identity(*type.referent().element) : std::string("i32")) + ">";
        }
        if (type.element && type.element->kind == Kind::Closure) return type_identity(*type.element);
        return std::string(type.is_mut() ? "&mut " : "&") +
            (type.element ? type_identity(*type.element) : std::string("void"));
    }
    if (type.kind == Kind::FnPtr && type.fn_sig) {
        std::string out = "fn(";
        for (std::size_t i = 0; i < type.fn_sig->params.size(); ++i) {
            if (i) out += ",";
            out += type_identity(type.fn_sig->params[i]);
        }
        out += ")->" + type_identity(type.fn_sig->result);
        return out;
    }
    if (type.kind == Kind::Closure) {
        const auto& fn = type.closure->body;
        return std::to_string(fn.pos.file) + ":" + fn.name;
    }
    if (is_option(type)) return "Option<" + type_identity(option_payload(*type.structure)) + ">";
    if (is_checked_result(type)) {
        return "Result<" + type_identity(result_success_type(*type.structure)) + "," +
               type_identity(result_error_type(*type.structure)) + ">";
    }
    if (type.kind == Kind::Array)
        return "[" + type_identity(*type.element) + ";" + std::to_string(type.length) + "]";
    if (type.kind == Kind::RangeValue) {
        const Structure& decl = *type.structure->decl;
        return "range:" + scoped_name(decl.pos.file, decl.name) + "@" + position_text(decl.pos);
    }
    if (type.kind == Kind::Struct) {
        const StructInfo& structure = *type.structure;
        if (&structure == checked_error_type().structure) return "builtin:Error";
        if (&structure == parse_error_type().structure) return "builtin:ParseError";
        if (&structure == lock_error_type().structure) return "builtin:LockError";
        if (const ClosureInfo* owned_future = structure.owned_future()) {
            const auto& closure = *owned_future;
            std::string identity = "future:" + scoped_name(structure.decl->pos.file, structure.decl->name) + "(";
            for (std::size_t i = 0; i < structure.fields.size(); ++i)
                identity += closure.captures[i].name + ":" + type_identity(structure.fields[i]) + ",";
            return identity + ")->" + type_identity(closure.future_result);
        }
        if (structure.is_tuple()) {
            std::string identity = "(";
            for (const auto& field : structure.fields) identity += type_identity(field) + ",";
            return identity + ")";
        }
        if (const Type* vec_elem = structure.vector_element()) return "Vec<" + type_identity(*vec_elem) + ">";
        if (structure.is_arc()) return "Arc<" + type_identity(structure.fields.front()) + ">";
        if (structure.is_box()) return "Box<" + type_identity(structure.fields.front()) + ">";
        if (structure.sync_kind() == SyncKind::Mutex)
            return "Mutex<" + type_identity(*structure.sync_payload()) + ">";
        if (structure.sync_kind() == SyncKind::MutexGuard)
            return "MutexGuard<" + type_identity(*structure.sync_payload()) + ">";
        if (structure.sync_kind() == SyncKind::RwLock)
            return "RwLock<" + type_identity(*structure.sync_payload()) + ">";
        if (structure.sync_kind() == SyncKind::RwLockReadGuard)
            return "RwLockReadGuard<" + type_identity(*structure.sync_payload()) + ">";
        if (structure.sync_kind() == SyncKind::RwLockWriteGuard)
            return "RwLockWriteGuard<" + type_identity(*structure.sync_payload()) + ">";
        if (const auto* marker = structure.coordinate_marker_ptr()) return "struct:" + marker->qualified_name;
        const auto nominal = "nominal:" + scoped_name(structure.decl->pos.file, structure.decl->name);
        if (!structure.type_argument) return nominal;
        std::string out = nominal + "<";
        const auto args = structure.all_type_arguments();
        for (std::size_t i = 0; i < args.size(); ++i) {
            if (i) out += ",";
            out += type_identity(args[i]);
        }
        out += ">";
        return out;
    }
    if (type.kind == Kind::Point && type.frame.marker)
        return "Point3<" + type.frame.marker->qualified_name + ">";
    if (type.kind == Kind::RawPtr)
        return std::string(type.is_mutable_ptr() ? "*mut " : "*const ") +
            (type.element ? type_identity(*type.element) : std::string("void"));
    if (type.kind == Kind::Slice)
        return std::string(type.is_mutable_slice() ? "&mut [" : "&[") +
            (type.element ? type_identity(*type.element) : std::string("void")) + "]";
    if (type.kind == Kind::Channel)
        return "Channel<" + (type.element ? type_identity(*type.element) : std::string("i32")) + ">";
    if (type.kind == Kind::Cell)
        return "Cell<" + (type.element ? type_identity(*type.element) : std::string("i32")) + ">";
    if (type.owned_text) return "String";
    return type_text(type);
}

void check(const Program& program, bool require_main, std::optional<char> safety_class) {
    detail::analyze(program, require_main, nullptr, nullptr, nullptr, safety_class);
}

} // namespace salus
