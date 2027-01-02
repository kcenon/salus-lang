#pragma once

#include "mir.hpp"
#include "mir_llvm_support.hpp"
#include "native_cell.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace salus::mir::llvm_codegen {

using PointParts = std::array<std::string, 3>;

inline constexpr std::size_t kIndirectUnboxedThreshold = 64u;

struct UnboxedStructLayout {
    bool eligible = false;
    bool needs_drop = false;
    std::size_t live_flag_index = none;
    std::size_t size = 0;
    std::size_t align = 1;
    std::string llvm_type;
    std::vector<std::string> variant_types;
    bool is_enum = false;
    bool repr_c = false;
};

struct UnboxedArrayLayout {
    bool eligible = false;
    bool needs_drop = false;
    std::size_t size = 0;
    std::size_t align = 1;
    std::string llvm_type;
};

struct UnboxedInfo {
    std::vector<UnboxedStructLayout> structs;
    std::vector<UnboxedArrayLayout> arrays;
    std::vector<std::string> repr_c_structs;
    std::vector<std::string> repr_c_arrays;
    bool has_boxed_struct = false;
    bool has_unboxed_drop = false;

    bool is_unboxed_struct(Type t) const {
        return t.kind == Type::Struct && t.shape < structs.size() && structs[t.shape].eligible;
    }
    bool is_unboxed_array(Type t) const {
        return t.kind == Type::Array && t.shape < arrays.size() && arrays[t.shape].eligible;
    }
    bool is_unboxed(Type t) const {
        return is_unboxed_struct(t) || is_unboxed_array(t);
    }
    bool type_needs_drop(Type t) const {
        if (is_unboxed_struct(t)) return structs[t.shape].needs_drop;
        if (is_unboxed_array(t)) return arrays[t.shape].needs_drop;
        return false;
    }
    std::size_t size_of(Type t) const {
        if (is_unboxed_struct(t)) return structs[t.shape].size;
        if (is_unboxed_array(t)) return arrays[t.shape].size;
        return 0;
    }
    std::string val_type(Type t) const {
        if (is_unboxed_struct(t)) return structs[t.shape].llvm_type;
        if (is_unboxed_array(t)) return arrays[t.shape].llvm_type;
        return llvm_detail::llvm_type(t);
    }
};

struct UnboxedDropUse {
    mutable std::set<std::size_t> drop_structs;
    mutable std::set<std::size_t> drop_arrays;
    mutable std::set<std::size_t> clear_structs;
    mutable std::set<std::size_t> clear_arrays;

    std::string record_drop(const UnboxedInfo& unboxed, Type t) const {
        if (unboxed.is_unboxed_struct(t)) {
            drop_structs.insert(t.shape);
            return "@salus.drop.s" + std::to_string(t.shape);
        }
        if (unboxed.is_unboxed_array(t)) {
            drop_arrays.insert(t.shape);
            return "@salus.drop.a" + std::to_string(t.shape);
        }
        llvm_detail::invalid("expected unboxed drop target");
    }

    std::string record_clear(const UnboxedInfo& unboxed, Type t) const {
        if (unboxed.is_unboxed_struct(t)) {
            clear_structs.insert(t.shape);
            return "@salus.clear.s" + std::to_string(t.shape);
        }
        if (unboxed.is_unboxed_array(t)) {
            clear_arrays.insert(t.shape);
            return "@salus.clear.a" + std::to_string(t.shape);
        }
        llvm_detail::invalid("expected unboxed clear target");
    }
};

struct Context {
    const Module& module;
    std::string_view source;
    bool hits;
    bool owning; // boxed struct, unboxed RAII drop, task runtime, live_io, or dynamic text requires unwind/drop runtime
    bool dynamic_text;
    llvm_detail::ConstantPool& pool;
    llvm_detail::RuntimeUse& runtime;
    const std::vector<bool>& ahead_kernels;
    const std::vector<bool>& suspendable;
    const UnboxedInfo& unboxed;
    const UnboxedDropUse& unboxed_uses;
    // LLVM 함수 속성은 선택적 personality 절보다 앞에 온다.
    std::string_view attributes;
    bool repl = false;
    bool skip_identity_finite_check = false;
    bool release = false;
    bool anti_attach = false;
    llvm_detail::DwarfBuilder* dwarf = nullptr;
    bool c_abi_ext = true;

    // 실행 오류를 보고할 파일 경로다. 가져온 모듈의 위치는 그 모듈의 경로로 보고한다.
    std::string_view source_of(Position pos) const {
        const std::string_view raw =
            pos.file != 0 && pos.file < module.sources.size() ? std::string_view(module.sources[pos.file]) : source;
        if (!release) return raw;
        const std::size_t sep = raw.find_last_of("/\\");
        return sep == std::string_view::npos ? raw : raw.substr(sep + 1);
    }

    // 다중 파일 모듈은 태스크 런타임과 --trace-mir 적중에 경로 표의 파일 번호를 함께 넘긴다. 산술 패닉은
    // 파일 경로 문자열을 직접 넘긴다(source_of).
    bool located() const { return !module.sources.empty(); }

    // 경로 표의 파일 번호다. 표 밖의 번호는 생성되지 않지만 시작 소스로 본다.
    std::uint32_t file_of(Position pos) const { return pos.file < module.sources.size() ? pos.file : 0; }

    std::string task_entry(const char* callee) const {
        return located() ? std::string(callee) + "_at" : std::string(callee);
    }

    std::string task_position(Position pos) const {
        if (!located()) return llvm_detail::position_args(pos);
        return "i32 " + std::to_string(file_of(pos)) + ", " + llvm_detail::position_args(pos);
    }
};


std::vector<bool> ahead_kernels(const Module& module, std::vector<Index> job_targets);
bool is_coro_suspending_op(const Instruction& ins);
void analyze_coroutines(const Module& module, bool repl,
                        std::vector<bool>& suspendable, std::vector<bool>& needs_sync);
const ArrayShape& shape_of(const Module& module, Type type);
const StructShape& structure_of(const Module& module, Type type);
std::size_t align_up(std::size_t offset, std::size_t alignment);
UnboxedInfo compute_unboxed_info(const Module& module, bool repl, bool dynamic_text, bool hits);
inline constexpr int repl_owner_field = 6;
int repl_value_field(const Module& module, Type type);
bool repl_widen_bit(Type type);
std::string repl_value_type(Type type);
bool target_uses_c_abi_ext(std::string_view target_triple);
std::string c_abi_ret_prefix(Type t, bool ext);
std::string c_abi_param_suffix(Type t, bool ext);

class FunctionEmitter {
public:
    FunctionEmitter(const Context& context, Index index, std::ostream& out, std::ostream* frame_types_out = nullptr)
        : ctx_(context), fn_(context.module.functions[index]), index_(index), out_(out),
          frame_types_out_(frame_types_out) {}

    void emit();
    void emit_coroutine();

private:
    const Context& ctx_;
    const Function& fn_;
    Index index_;
    std::ostream& out_;
    std::ostream* frame_types_out_ = nullptr;
    unsigned next_temp_ = 0;
    unsigned next_label_ = 0;
    bool open_ = false;
    bool has_counted_slots_ = false; // 계수되는 모든 프레임 참조(복사 배열, 동적 텍스트, 빌더)다.
    bool format_slot_ = false;     // %fmt는 생성 중인 포맷 빌더를 보관한다.
    bool exit_used_ = false;
    bool cleanup_ = false;   // 예외를 던지는 호출은 %lpad로 되감기는 invoke다.
    bool lpad_used_ = false;
    bool coroutine_ = false;
    bool has_child_calls_ = false;
    bool has_supervise_ = false;
    bool has_sync_ops_ = false;
    bool has_extern_call_ = false;
    Index current_pc_ = 0;
    struct FfiMarshalAlloca {
        Index pc = 0;
        std::size_t param = 0;
        std::string llvm_type;
    };
    struct UnboxOldAlloca {
        Index pc = 0;
        Type type{};
    };
    struct UnboxArgAlloca {
        Index pc = 0;
        std::size_t param = 0;
        Type type{};
    };
    struct SecretStagingAlloca {
        Index pc = 0;
        std::string llvm_type;
    };
    std::vector<FfiMarshalAlloca> ffi_marshals_;
    std::vector<SecretStagingAlloca> secret_staging_allocas_;
    std::vector<UnboxOldAlloca> unbox_old_allocas_;
    std::vector<UnboxOldAlloca> unbox_discard_allocas_;
    std::vector<UnboxArgAlloca> unbox_arg_allocas_;
    std::vector<Index> suspend_id_;
    std::vector<Index> slot_field_;
    std::vector<bool> owner_slot_;
    std::vector<bool> place_ref_slot_;
    std::vector<bool> leader_;
    std::vector<bool> job_poll_;
    std::uint32_t subprogram_id_ = 0;
    std::uint32_t current_dbg_loc_ = 0;

    void emit_impl(bool as_coroutine);
    void forbid_class_c_alloc(Position pos, std::string_view what) const;
    void emit_sync_prologue();
    void emit_coro_frame_and_ctor();
    void line(std::string_view text);
    salus::native::OwnedChild child_kind_of(Type type) const;
    static bool is_arc_type(const Module& module, Type type);
    std::string temp();
    std::string fresh_label();
    void start_block(std::string_view label);
    bool owns_type(Type type) const;
    bool is_copy_array(Type type) const;
    bool is_boxed_copy_array(Type type) const;
    bool is_counted_text(Type type) const;
    bool is_counted(Type type) const;
    bool is_unboxed_borrowed_slot(Index s) const;
    std::string val_llvm_type(Type t) const;
    std::string slot_llvm_type(Index s) const;
public:
    static bool has_owner_param(const Function& fn, Index p);
private:
    bool is_unboxed_param_borrowed(const Function& fn, Index p) const;
    bool is_unboxed_indirect(Type t) const;
    bool is_unboxed_indirect_param(const Function& fn, Index p) const;
    bool is_unboxed_indirect_ret(const Function& fn) const;
    std::string param_llvm_type(const Function& fn, Index p) const;
    std::string ret_llvm_type(const Function& fn) const;
    std::string coro_result_storage_type(const Function& fn) const;
    void emit_unbox_temp_allocas();
    void emit_unboxed_copy(std::string_view dst_ptr, std::string_view src_ptr, Type t);
    void emit_clear_unboxed_at(std::string_view ptr_val, Type t);
    void emit_drop_unboxed_at(std::string_view ptr_val, Type t, bool in_lpad);
    std::string unboxed_ptr(Index s);
    std::string load_unboxed_val(Index s);
    std::string load_value(Index s);
    void store_borrowed_ptr(Index dst, std::string_view ptr_val);
    void store_unboxed_owned(Index dst, Type type, std::string_view val);
    void find_leaders();
    bool types_match(Type a, Type b) const;
    Type slot_type(Index slot) const;
    Index arg(const Instruction& ins, std::size_t k) const;
    std::string load(Index slot);
    void store(Index dst, Type type, std::string_view value);
    void clear(Index slot);
    void retain(const std::string& handle, Type type);
    void release(const std::string& handle, Type type);
    std::string throwing_call(const std::string& result_type, std::string_view callee,
                              const std::string& arguments);
    void drop_owned(const std::string& handle);
    void assign(Index dst, Type type, const std::string& value, bool owned);
    void place_owned(Index dst, Type type, const std::string& handle);
    std::pair<std::string, std::string> text_parts(const std::string& text);
    void hit(std::string_view point, Position pos);
    void fail_ptr(Position pos, const std::string& text);
    void fail(Position pos, std::string_view message);
    void check(const std::string& ok, Position pos, std::string_view panic, std::string_view message);
    std::string finite_f64(const std::string& value);
    void require_finite(const std::string& value, Position pos, std::string_view message);
    void require_finite32(const std::string& value, Position pos, std::string_view message);
    std::string extend_unsigned(Index src, Type target);
    void instruction(const Instruction& ins);
    void copy(const Instruction& ins);
    void unary(const Instruction& ins);
    void binary(const Instruction& ins);
    std::string checked_i32(const std::string& wide, Position pos, std::string_view overflow);
    void i8_arithmetic(const Instruction& ins, const std::string& a, const std::string& b);
    void i16_arithmetic(const Instruction& ins, const std::string& a, const std::string& b);
    void i32_arithmetic(const Instruction& ins, const std::string& a, const std::string& b);
    void i64_arithmetic(const Instruction& ins, const std::string& a, const std::string& b);
    void u32_arithmetic(const Instruction& ins, const std::string& a, const std::string& b);
    void u64_arithmetic(const Instruction& ins, const std::string& a, const std::string& b);
    void usize_arithmetic(const Instruction& ins, const std::string& a, const std::string& b);
    void bitwise_op(const Instruction& ins, Type type, const std::string& a, const std::string& b);
    void float_bound(const Instruction& ins);
    void float_arithmetic(const Instruction& ins, Type type, const std::string& a, const std::string& b);
    void scale(const Instruction& ins);
    void compare(const Instruction& ins, Type type, const std::string& a, const std::string& b);
    std::string array_at(const std::string& handle, const std::string& index);
    void marshal_boxed_struct_to_c(const std::string& obj_ptr, Type struct_ty, const std::string& c_ptr);
    void marshal_boxed_array_to_c(const std::string& arr_handle, Type arr_ty, const std::string& c_ptr);
    void marshal_c_to_boxed_struct(const std::string& c_ptr, Type struct_ty, const std::string& obj_ptr);
    void marshal_c_to_boxed_array(const std::string& c_ptr, Type arr_ty, const std::string& slot_cell);
    void range(const Instruction& ins);
    std::string owned_cell(const std::string& object, const std::string& index);
    std::string owned_new(std::int32_t count, const std::string& destructor, const std::string& drop_hit,
                          Position pos, Index destructor_index = none);
    void store_child(const std::string& object, std::int32_t index, Type type, Index src);
    void make_array(const Instruction& ins);
    void index_array(const Instruction& ins);
    void array_set(const Instruction& ins);
    void array_detach(const Instruction& ins);
    void make_slice(const Instruction& ins);
    void slice_len(const Instruction& ins);
    void slice_index(const Instruction& ins);
    void slice_set(const Instruction& ins);
    void make_struct(const Instruction& ins);
    void vector_operation(const Instruction& ins);
    std::string vector_length(const std::string& object);
    void field(const Instruction& ins);
    void store_field(const Instruction& ins);
    void drop(const Instruction& ins);
    std::string coro_position(Position pos) const;
    std::string coro_suspend_req(const std::string& result_type, std::string_view req_symbol,
                                 const std::string& req_args);
    void coro_task_req(const Instruction& ins, const char* req_symbol, bool& used, Type result,
                       std::initializer_list<Type> parameters);
    void task_call(const Instruction& ins, const char* callee, Type result,
                   std::initializer_list<Type> parameters);
    void poll_jump(const Instruction& ins);
    void cancel_return(const Instruction& ins);
    void spawn(const Instruction& ins);
    void supervise(const Instruction& ins);
    void ref_address(const Instruction& ins);
    std::string field_address(Index base, std::int64_t variant, Index field);
    void ref_field(const Instruction& ins);
    void ref_index(const Instruction& ins);
    void ref_read(const Instruction& ins);
    void ref_write(const Instruction& ins);
    void raw_ptr_from_ref(const Instruction& ins);
    void raw_ptr_read(const Instruction& ins);
    void raw_ptr_write(const Instruction& ins);
    void slice_from_raw_parts(const Instruction& ins);
    void fn_ref(const Instruction& ins);
    void call_indirect(const Instruction& ins);
    void call(const Instruction& ins);
    void repl_call(const Instruction& ins, const Function& callee, const std::vector<std::string>& values,
                   const std::string& depth);
    void print_call(const char* symbol, const std::string& args);
    void print(const Instruction& ins);
    void format(const Instruction& ins);
    void live_call(const Instruction& ins);
    void text_call(const Instruction& ins, const char* callee, bool& used, Type result,
                   std::initializer_list<Type> parameters);
    PointParts point_parts(const std::string& point);
    std::string make_point_value(const PointParts& parts);
    void make_point(const Instruction& ins);
    void affine_flip(const Instruction& ins);
    void apply_affine(const Instruction& ins);
    void distance(const Instruction& ins);
    void guard(const Instruction& ins);
    void branch(const Instruction& ins);
    bool exports_repl_bindings() const;
    void export_repl_bindings();
    void ret(const Instruction& ins);
    void emit_channel_send(const Instruction& ins);
    void emit_channel_recv(const Instruction& ins);
    void emit_sync_new(const Instruction& ins);
    void emit_sync_acquire(const Instruction& ins);
    void emit_guard_op(const Instruction& ins);
    void release_counted_slots();
    void emit_exit();
    void unwind_drop(Index slot);
    void emit_landing_pad();
    void emit_extern_call(const Instruction& ins);
    void emit_audit(const Instruction& ins);
};

void emit_destructor_callback(const Context& ctx, Index function, std::ostream& out);
void emit_unboxed_drop_helpers(const Context& ctx, std::ostream& out);
void emit_drop_hit(const Context& ctx, std::ostream& out);
void emit_trace(const Function& entry, bool result, llvm_detail::RuntimeUse& runtime, std::ostream& out);
std::string emit_entry_call(const Context& ctx, std::ostream& out, std::uint32_t dbg_loc = 0);
void emit_entry_report(const Context& ctx, bool trace, const std::string& status, std::ostream& out);
std::string emit_source_table(const Context& ctx, std::ostream& out);
std::string template_args(const Context& ctx, const std::string& recording);
int schedule_order(const RunOptions& options);
void emit_recordable_main(const Context& ctx, bool result, const RunOptions& options, const std::string& recording,
                          std::ostream& out);
void emit_release_main(const Context& ctx, bool result, std::ostream& out);
void emit_self_contained_main(const Context& ctx, std::ostream& out);
void emit_main(const Context& ctx, bool result, std::ostream& out);
void emit_task_callback(const Context& ctx, Index function, std::ostream& out);
void emit_coro_task_callback(const Context& ctx, Index function, std::ostream& out);
void emit_supervise_notify_callback(const Context& ctx, Index function, std::ostream& out);
std::string emit_coro_entry_helpers(const Context& ctx, std::ostream& out);
void emit_tasks_main(const Context& ctx, const RunOptions& options, const std::string* recording, std::ostream& out);

} // namespace salus::mir::llvm_codegen
