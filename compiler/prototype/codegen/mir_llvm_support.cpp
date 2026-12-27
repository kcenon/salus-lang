#include "mir_llvm_support.hpp"

#include <bit>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace salus::mir::llvm_detail {

[[noreturn]] void invalid(const std::string& what) {
    throw std::logic_error("emit_llvm: " + what);
}

std::string llvm_type(Type type) {
    switch (type.kind) {
    case Type::Unit: return "void";
    case Type::I8:
    case Type::U8: return "i8";
    case Type::I16:
    case Type::U16: return "i16";
    case Type::I32: case Type::U32: case Type::Char: return "i32";
    case Type::I64: case Type::U64: case Type::USize: return "i64";
    case Type::RawPtr: return "ptr";
    case Type::Range: return "[3 x i64]";
    case Type::F64: return "double";
    case Type::F32: return "float";
    case Type::Bool: return "i1";
    case Type::Text:
    case Type::Phi:
    case Type::PatientId: return "ptr";
    case Type::CellRef: return "ptr";
    case Type::Ref: return "ptr";
    case Type::FnPtr: return "ptr";
    case Type::Array: return "ptr";
    case Type::Slice: return "{ ptr, i32, i32 }";
    case Type::Struct: return "ptr";
    case Type::Channel:
    case Type::TaskScope:
    case Type::Atomic: return "i32";
    case Type::PointLps:
    case Type::PointRas:
    case Type::PointSpace: return std::string(kPointType);
    case Type::AffineLpsRas:
    case Type::AffineRasLps: return "i1";
    }
    invalid("unknown type");
}

bool is_array(Type type) { return type.kind == Type::Array; }

bool is_text_like(Type type) {
    return type == Type::Text || type == Type::Phi || type == Type::PatientId;
}

std::string task_symbol(std::size_t index) {
    return "@salus.task." + std::to_string(index);
}

std::string coro_frame_type(Index index) {
    return "%salus.frame." + std::to_string(index);
}

std::string coro_new_symbol(Index index) {
    return "@salus.coro_new." + std::to_string(index);
}

std::string coro_poll_symbol(Index index) {
    return "@salus.coro_poll." + std::to_string(index);
}

std::string coro_task_symbol(Index index) {
    return "@salus.coro_task." + std::to_string(index);
}

std::string escape_bytes(std::string_view bytes) {
    std::string out;
    out.reserve(bytes.size());
    for (const char ch : bytes) {
        const auto byte = static_cast<unsigned char>(ch);
        if (byte >= 0x20 && byte < 0x7F && byte != '"' && byte != '\\') {
            out += ch;
        } else {
            out += '\\';
            out += kHexDigits[byte >> 4];
            out += kHexDigits[byte & 0xF];
        }
    }
    return out;
}

std::string double_bits(double value) {
    const auto bits = std::bit_cast<std::uint64_t>(value);
    std::string out = "0x";
    for (int shift = 60; shift >= 0; shift -= 4) {
        out += kHexDigits[(bits >> shift) & 0xF];
    }
    return out;
}

std::string float32_bits(float value) {
    return "bitcast (i32 " + std::to_string(std::bit_cast<std::uint32_t>(value)) + " to float)";
}

std::string function_symbol(Index index) { return "@salus.fn." + std::to_string(index); }
std::string destructor_symbol(Index function) { return "@salus.dtor." + std::to_string(function); }
std::string slot_name(Index slot) { return "%s" + std::to_string(slot); }
std::string pc_label(Index pc) { return "pc" + std::to_string(pc); }

bool is_arithmetic(std::string_view op) {
    return op == "+" || op == "-" || op == "*" || op == "/" || op == "%";
}

std::string position_args(Position pos) {
    return "i32 " + std::to_string(pos.line) + ", i32 " + std::to_string(pos.column);
}

std::string ConstantPool::bytes(const std::string& data) {
    return "@.str." + std::to_string(intern(data));
}

std::string ConstantPool::c_string(std::string_view data) {
    std::string terminated(data);
    terminated.push_back('\0');
    return bytes(terminated);
}

std::string ConstantPool::text(const std::string& data) {
    const auto index = intern(data);
    text_headers_.insert(index);
    return "@.text." + std::to_string(index);
}

void ConstantPool::emit(std::ostream& out, std::string_view bytes_section) const {
    for (const auto i : text_headers_) {
        out << "@.text." << i << " = private unnamed_addr constant " << kTextHeader << " { i64 0, ptr @.str."
            << i << ", i64 " << entries_[i].size() << " }\n";
    }
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const std::string& data = entries_[i];
        out << "@.str." << i << " = private unnamed_addr constant [" << data.size() << " x i8] ";
        if (data.empty()) {
            out << "zeroinitializer";
        } else {
            out << "c\"" << escape_bytes(data) << '"';
        }
        out << bytes_section << ", align 1\n";
    }
    if (!entries_.empty()) {
        out << '\n';
    }
}

std::size_t ConstantPool::intern(const std::string& data) {
    const auto [it, inserted] = ids_.try_emplace(data, entries_.size());
    if (inserted) entries_.push_back(data);
    return it->second;
}

std::string RuntimeUse::task(std::string_view declaration) const {
    std::string text(declaration);
    if (!located) return text;
    text.insert(text.find('('), "_at");
    text.insert(text.rfind(')'), ", i32");
    return text;
}

void RuntimeUse::emit(std::ostream& out) const {
    const std::pair<bool, std::string> declarations[] = {
        {write_i32, "declare void @salus_write_i32(i32)"},
        {write_i32_quantity, "declare void @salus_write_i32_quantity(i32, ptr, i64)"},
        {write_u32, "declare void @salus_write_u32(i32)"},
        {write_u64, "declare void @salus_write_u64(i64)"},
        {write_char, "declare void @salus_write_char(i32)"},
        {write_i64, "declare void @salus_write_i64(i64)"},
        {write_i64_quantity, "declare void @salus_write_i64_quantity(i64, ptr, i64)"},
        {duration_from_seconds, "declare i32 @salus_duration_from_secs(double, ptr)"},
        {write_range, "declare void @salus_write_range(ptr)"},
        {write_f64, "declare void @salus_write_f64(double)"},
        {write_f32, "declare void @salus_write_f32(float, ptr, i64)"},
        {write_quantity, "declare void @salus_write_quantity(double, ptr, i64)"},
        {write_bool, "declare void @salus_write_bool(i32)"},
        {write_text, "declare void @salus_write_text(ptr, i64)"},
        {audit, "declare void @salus_audit(ptr, i64)"},
        {audit_event, "declare ptr @salus_audit_event(ptr, ptr, i64)"},
        {audit_validate, "declare ptr @salus_audit_validate_phi_reason(ptr, i64)"},
        {text_equal, "declare i32 @salus_text_equal(ptr, i64, ptr, i64)"},
        {assume, "declare void @llvm.assume(i1)"},
        {memmove, "declare void @llvm.memmove.p0.p0.i64(ptr, ptr, i64, i1 immarg)"},
        {ffi_fenv,
         "declare void @salus_ffi_fenv_save(ptr)\n"
         "declare void @salus_ffi_fenv_restore(ptr, ptr)"},
        {fail, "declare void @salus_fail(ptr, i32, i32, ptr) cold noreturn"},
        {hit, "declare void @salus_hit(ptr, i32, i32)"},
        {hit_at, "declare void @salus_hit_at(ptr, ptr, i32, i32, i32)"},
        {result_unit, "declare void @salus_result_unit()"},
        {result_i32, "declare void @salus_result_i32(i32)"},
        {result_checked, "declare void @salus_result_checked(i32, i32)"},
        {fabs, "declare double @llvm.fabs.f64(double)"},
        {minimum, "declare double @llvm.minimum.f64(double, double)"},
        {maximum, "declare double @llvm.maximum.f64(double, double)"},
        {array_new, "declare ptr @salus_array_new(i32, i32)"},
        {array_at, "declare ptr @salus_array_at(ptr, i32)"},
        {array_retain, "declare void @salus_array_retain(ptr)"},
        {array_release, "declare void @salus_array_release(ptr)"},
        {array_for_write, "declare ptr @salus_array_for_write(ptr, i32, i32)"},
        {array_slice,
         "declare ptr @salus_array_slice_data(ptr, i32, i32)\n"
         "declare i32 @salus_array_slice_stride(ptr)"},
        {owned_new, "declare ptr @salus_owned_new(i32, ptr, ptr, i32, i32)"},
        {owned_cell, "declare ptr @salus_owned_cell(ptr, i32)"},
        {owned_tag, "declare void @salus_owned_tag(ptr, i32, i32)"},
        {owned_drop, "declare void @salus_owned_drop(ptr, i32)"},
        {owned_assign, "declare void @salus_owned_assign(ptr, ptr, i32)"},
        {owned_clone_copy, "declare ptr @salus_owned_clone_copy(ptr)"},
        {unboxed_dtor, "declare void @salus_unboxed_dtor(ptr, ptr, i32)"},
        {object_slice,
         "declare ptr @salus_object_slice_data(ptr, i32, i32)\n"
         "declare i32 @salus_object_slice_stride()"},
        {arc, "declare ptr @salus_arc_wrap(ptr)"},
        {arc, "declare ptr @salus_arc_clone(ptr)"},
        {arc, "declare ptr @salus_arc_borrow(ptr)"},
        {vector_len, "declare i32 @salus_vector_len(ptr)"},
        {vector_append, "declare ptr @salus_vector_append(ptr, i32)"},
        {vector_erase, "declare void @salus_vector_erase(ptr, i32)"},
        {vector_swap_erase, "declare void @salus_vector_swap_erase(ptr, i32)"},
        {vector_retain, "declare void @salus_vector_retain_keep(ptr, i32)"},
        {vector_retain, "declare void @salus_vector_retain_reject(ptr, i32)"},
        {vector_retain, "declare void @salus_vector_retain_finish(ptr)"},
        {raise, "declare void @salus_raise(ptr, i32, i32, ptr) cold noreturn"},
        {check_call, "declare void @salus_check_call(i32, ptr, ptr, i32, i32)"},
        {check_call_fail, "declare void @salus_check_call_fail(i32, ptr, ptr, i32, i32)"},
        {try_main, "declare i32 @salus_try_main(ptr)"},
        {personality, "declare i32 @__gxx_personality_v0(...)"},
        {channel_new, task("declare i32 @salus_channel_new(i32, i32, i32)")},
        {scope_open, task("declare i32 @salus_scope_open(i32, i32)")},
        {scope_join, task("declare void @salus_scope_join(i32, i32, i32)")},
        {channel_send, task("declare void @salus_channel_send(i32, i32, i32, i32)")},
        {channel_receive, task("declare i32 @salus_channel_receive(i32, i32, i32)")},
        {args_new, "declare ptr @salus_args_new(i32)"},
        {args_cell, "declare ptr @salus_args_cell(ptr, i32)"},
        {args_keep_array, "declare void @salus_args_keep_array(ptr, i32, ptr)"},
        {args_keep_owned, "declare void @salus_args_keep_owned(ptr, i32, ptr)"},
        {chan_box,
         "declare ptr @salus_chan_box_new(i32)\n"
         "declare ptr @salus_chan_box_cell(ptr)\n"
         "declare void @salus_chan_box_take(ptr)"},
        {channel_send_box, task("declare void @salus_channel_send_box(i32, ptr, i32, i32)")},
        {channel_recv_box, task("declare ptr @salus_channel_recv_box(i32, i32, i32)")},
        {coro_req_send_box, "declare void @salus_coro_req_send_box(ptr, i32, ptr, i32, i32, i32)"},
        {coro_req_recv_box,
         "declare void @salus_coro_req_recv_box(ptr, i32, i32, i32, i32)\n"
         "declare ptr @salus_coro_take_box(ptr)"},
        {sync_mutex,
         "declare ptr @salus_mutex_new(i32, i32, i32)\n"
         "declare ptr @salus_mutex_cell(ptr)\n"
         "declare i32 @salus_mutex_lock(ptr, i32, ptr, ptr, i32, i32)\n"
         "declare i32 @salus_mutex_is_poisoned(ptr)\n"
         "declare void @salus_mutex_clear_poison(ptr)\n"
         "declare i32 @salus_mutex_into_inner(ptr, ptr)"},
        {sync_rwlock,
         "declare ptr @salus_rwlock_new(i32, i32, i32)\n"
         "declare ptr @salus_rwlock_cell(ptr)\n"
         "declare i32 @salus_rwlock_acquire(ptr, i32, ptr, ptr, i32, i32)\n"
         "declare i32 @salus_rwlock_is_poisoned(ptr)\n"
         "declare void @salus_rwlock_clear_poison(ptr)\n"
         "declare i32 @salus_rwlock_into_inner(ptr, ptr)"},
        {sync_guard,
         "declare ptr @salus_guard_cell(ptr)\n"
         "declare void @salus_guard_drop_old(ptr, ptr)"},
        {task_spawn, task("declare void @salus_task_spawn(i32, ptr, ptr, i32, i32)")},
        {task_supervise, "declare i32 @salus_task_supervise_at(i32, i32, ptr, ptr, ptr, i32, i32, i32)"},
        {job_spawn, task("declare void @salus_job_spawn(i32, ptr, ptr, i32, i32, i32)")},
        {job_spawn_ahead, task("declare void @salus_job_spawn_ahead(i32, ptr, ptr, i32, i32, i32)")},
        {job_poll, "declare void @salus_job_poll()"},
        {job_next, task("declare i32 @salus_job_next(i32, i32, i32)")},
        {tasks_main, "declare i32 @salus_tasks_main(i32, ptr, ptr, ptr, i32, i32, i32, i32, ptr, ptr)"},
        {tasks_main_path, "declare i32 @salus_tasks_main_path(i32, ptr, ptr, ptr, i32, i32, i32, i32, ptr, ptr, ptr)"},
        {tasks_main_pinned, "declare i32 @salus_tasks_main_pinned(i32, ptr, ptr, ptr, i32, i32, i32, i32, ptr, ptr, ptr, ptr)"},
        {tasks_main_sources, "declare i32 @salus_tasks_main_sources(i32, ptr, ptr, ptr, i32, i32, i32, i32, i32, ptr, ptr, ptr, ptr)"},
        {tasks_main_located, "declare i32 @salus_tasks_main_located(i32, ptr, ptr, ptr, i32, i32, i32, i32, i32, ptr, ptr, ptr, ptr)"},
        {tasks_main_native, "declare i32 @salus_tasks_main_native(i32, ptr, ptr, ptr, i32, i32, i32, i32, i32, ptr, ptr, ptr, ptr, ptr, ptr, i64)"},
        {native_main, "declare i32 @salus_native_main(i32, ptr, ptr, ptr, i32, i32, ptr, i64)"},
        {tasks_main_native_result, "declare i32 @salus_tasks_main_native_result(i32, ptr, ptr, ptr, i32, i32, i32, i32, i32, ptr, ptr, ptr, ptr, ptr, ptr, i64)"},
        {native_main_result, "declare i32 @salus_native_main_result(i32, ptr, ptr, ptr, i32, i32, ptr, i64)"},
        {tasks_main_result, "declare i32 @salus_tasks_main_result(i32, ptr, ptr, ptr, i32, i32, i32, i32, i32, ptr, ptr, ptr, ptr, ptr)"},
        {tasks_main_result_release, "declare i32 @salus_tasks_main_result_release(i32, ptr, ptr, ptr, i32, i32, i32, i32, i32, ptr, ptr, ptr, ptr, ptr)"},
        {native_main_release, "declare i32 @salus_native_main_release(i32, ptr, ptr)"},
        {native_main_result_release, "declare i32 @salus_native_main_result_release(i32, ptr, ptr)"},
        {release_harden, "declare void @salus_release_harden()"},
        {release_harden_anti_attach, "declare void @salus_release_harden_anti_attach()"},
        {timed_open, task("declare i32 @salus_timed_open(i32, i32, i32)")},
        {scope_close, task("declare i32 @salus_scope_close(i32, i32, i32)")},
        {scope_expired, "declare i32 @salus_scope_expired(i32)"},
        {task_cancelled, "declare i32 @salus_task_cancelled()"},
        {clock_now, task("declare i32 @salus_clock_now(i32, i32)")},
        {sleep_until, task("declare void @salus_sleep_until(i32, i32, i32)")},
        {atomic_new, task("declare i32 @salus_atomic_new(i32, i32, i32)")},
        {atomic_load, task("declare i32 @salus_atomic_load(i32, i32, i32)")},
        {atomic_store, task("declare void @salus_atomic_store(i32, i32, i32, i32)")},
        {hypot3, "declare double @salus_hypot3(double, double, double)"},
        {write_point, "declare void @salus_write_point(double, double, double, ptr, i64)"},
        {text_retain, "declare void @salus_text_retain(ptr)"},
        {text_release, "declare void @salus_text_release(ptr)"},
        {format_new, "declare ptr @salus_format_new()"},
        {format_append, "declare void @salus_format_append(ptr, i32, ptr, ptr, i64)"},
        {args_keep_text, "declare void @salus_args_keep_text(ptr, i32, ptr)"},
        {live_call, "declare i32 @salus_live_call(i32, i32, i32, i32, i32, ptr, ptr, ptr, ptr, ptr, ptr, i32, i32)"},
        {live_task_options, "declare i32 @salus_live_task_options(i32, ptr)"},
        {live_set_args, "declare void @salus_live_set_args(i32, ptr)"},
        {read_line, "declare ptr @salus_read_line()"},
        {text_field, "declare ptr @salus_text_field(ptr, ptr, i32)"},
        {text_field_count, "declare i32 @salus_text_field_count(ptr, ptr)"},
        {text_byte_len, "declare i32 @salus_text_byte_len(ptr)"},
        {text_contains_only, "declare i32 @salus_text_contains_only(ptr, ptr)"},
        {text_trim, "declare ptr @salus_text_trim(ptr)"},
        {text_contains, "declare i32 @salus_text_contains(ptr, ptr)"},
        {text_starts_with, "declare i32 @salus_text_starts_with(ptr, ptr)"},
        {text_ends_with, "declare i32 @salus_text_ends_with(ptr, ptr)"},
        {text_replace, "declare ptr @salus_text_replace(ptr, ptr, ptr)"},
        {text_byte_at, "declare i32 @salus_text_byte_at(ptr, i32)"},
        {text_slice, "declare ptr @salus_text_slice(ptr, i32, i32)"},
        {text_index_of, "declare i32 @salus_text_index_of(ptr, ptr)"},
        {text_parse_int_ok, "declare i32 @salus_text_parse_int_ok(ptr, i32)"},
        {text_valid_code, "declare i32 @salus_text_valid_code(ptr, i32)"},
        {text_parse_int_value, "declare i64 @salus_text_parse_int_value(ptr, i32)"},
        {i32_checked_convert, "declare i32 @salus_i32_checked_convert(i32, i64, i64, i32, ptr)"},
        {i64_checked_convert, "declare i32 @salus_i64_checked_convert(i64, i64, i64, i32, ptr)"},
        {i32_round_convert, "declare i32 @salus_i32_round_convert(i32, i64, i64, i32, i32, ptr)"},
        {i64_round_convert, "declare i32 @salus_i64_round_convert(i64, i64, i64, i32, i32, ptr)"},
        {text_cstr, "declare ptr @salus_text_cstr_alloc(ptr)\ndeclare void @salus_text_cstr_free(ptr)"},
        {text_from_cstr, "declare ptr @salus_text_from_cstr(ptr)"},
        {secret_ops,
         "declare ptr @salus_secret_from_text(ptr, i32)\n"
         "declare ptr @salus_secret_from_bytes(ptr)\n"
         "declare ptr @salus_secret_from_u8_array(ptr, i32)\n"
         "declare ptr @salus_secret_from_raw(ptr, i64)\n"
         "declare i32 @salus_secret_ct_eq(ptr, ptr)\n"
         "declare i32 @salus_secret_byte_len(ptr)\n"
         "declare i32 @salus_secret_try_mlock(ptr)"},
        {secret_cstr,
         "declare ptr @salus_secret_cstr_alloc(ptr)\n"
         "declare ptr @salus_text_secret_cstr_alloc(ptr)\n"
         "declare i32 @salus_secret_cstr_has_nul(ptr)\n"
         "declare void @salus_secret_cstr_free(ptr)"},
        {patient_id_ops,
         "declare ptr @salus_patient_id_normalize(ptr)\n"
         "declare i32 @salus_patient_id_ct_eq(ptr, ptr)\n"
         "declare i32 @salus_patient_id_is_empty(ptr)"},
        {audit_checkpoint_c,
         "declare i32 @salus_rt_audit_write_checkpoint(ptr, ptr, ptr)\n"
         "declare i32 @salus_rt_audit_verify_with_checkpoint(ptr, ptr, ptr)"},
        {coro_core,
         "declare ptr @salus_coro_alloc(i64)\n"
         "declare void @salus_coro_free(ptr)\n"
         "declare void @salus_coro_free_with(ptr, ptr)\n"
         "declare void @salus_coro_register_entry(ptr, ptr, ptr)\n"
         "declare i32 @salus_coro_take_reply(ptr)"},
        {coro_req_send, "declare void @salus_coro_req_send(ptr, i32, i32, i32, i32, i32)"},
        {coro_req_recv, "declare void @salus_coro_req_recv(ptr, i32, i32, i32, i32)"},
        {coro_req_join, "declare void @salus_coro_req_join(ptr, i32, i32, i32, i32)"},
        {coro_req_close, "declare void @salus_coro_req_close(ptr, i32, i32, i32, i32)"},
        {coro_req_spawn, "declare void @salus_coro_req_spawn(ptr, i32, ptr, ptr, ptr, i32, i32, i32)"},
        {coro_req_spawn_job, "declare void @salus_coro_req_spawn_job(ptr, i32, ptr, ptr, ptr, ptr, i32, i32, i32, i32, i32)"},
        {coro_req_next_job, "declare void @salus_coro_req_next_job(ptr, i32, i32, i32, i32)"},
        {coro_req_sleep, "declare void @salus_coro_req_sleep(ptr, i32, i32, i32, i32)"},
        {coro_req_load, "declare void @salus_coro_req_load(ptr, i32, i32, i32, i32)"},
        {coro_req_store, "declare void @salus_coro_req_store(ptr, i32, i32, i32, i32, i32)"},
        {coro_live_io, "declare void @salus_coro_req_live_io(ptr, i32, i32, i32, i32, i32, ptr, ptr, ptr, ptr, ptr, ptr, i32, i32)"},
        {coro_supervise,
         "declare ptr @salus_coro_supervise_new(i32, i32, ptr, ptr, ptr, ptr, i32, i32, i32)\n"
         "declare i32 @salus_coro_supervise_poll(ptr, ptr, ptr)\n"
         "declare void @salus_coro_supervise_free(ptr)"},
    };
    bool any = false;
    for (const auto& [used, text] : declarations) {
        if (used) {
            out << text << '\n';
            any = true;
        }
    }
    if (any) {
        out << '\n';
    }
}

bool RuntimeUse::needs_runtime() const {
    std::ostringstream declared;
    emit(declared);
    return declared.str().find("@salus_") != std::string::npos;
}

DwarfBuilder::DwarfBuilder(std::string_view primary_source) {
    cu_id_ = alloc_id();
    dwarf_ver_id_ = alloc_id();
    debug_ver_id_ = alloc_id();
    sub_type_id_ = alloc_id();
    primary_file_id_ = file(primary_source.empty() ? "module.sal" : primary_source);
    records_.emplace_back(
        cu_id_,
        "distinct !DICompileUnit(language: DW_LANG_C99, file: !" + std::to_string(primary_file_id_) +
            ", producer: \"salus\", isOptimized: false, runtimeVersion: 0, emissionKind: LineTablesOnly)");
    records_.emplace_back(dwarf_ver_id_, "!{i32 7, !\"Dwarf Version\", i32 4}");
    records_.emplace_back(debug_ver_id_, "!{i32 2, !\"Debug Info Version\", i32 3}");
    records_.emplace_back(sub_type_id_, "!DISubroutineType(types: !{})");
}

std::uint32_t DwarfBuilder::file(std::string_view path) {
    const std::string key(path.empty() ? "module.sal" : path);
    if (const auto it = files_.find(key); it != files_.end()) return it->second;
    const std::uint32_t id = alloc_id();
    files_.emplace(key, id);
    const std::filesystem::path fs_path(key);
    const std::string filename = fs_path.filename().empty() ? key : fs_path.filename().string();
    const std::string directory = fs_path.parent_path().empty() ? "." : fs_path.parent_path().string();
    records_.emplace_back(
        id,
        "!DIFile(filename: \"" + escape_bytes(filename) +
            "\", directory: \"" + escape_bytes(directory) + "\")");
    return id;
}

std::uint32_t DwarfBuilder::subprogram(std::string_view name, std::string_view linkage_name,
                                       std::string_view path, int line) {
    const std::uint32_t file_id = file(path);
    const std::uint32_t id = alloc_id();
    const int safe_line = line > 0 ? line : 1;
    subprogram_files_[id] = file_id;
    records_.emplace_back(
        id,
        "distinct !DISubprogram(name: \"" + escape_bytes(name) +
            "\", linkageName: \"" + escape_bytes(linkage_name) +
            "\", scope: !" + std::to_string(file_id) +
            ", file: !" + std::to_string(file_id) +
            ", line: " + std::to_string(safe_line) +
            ", type: !" + std::to_string(sub_type_id_) +
            ", scopeLine: " + std::to_string(safe_line) +
            ", spFlags: DISPFlagLocalToUnit | DISPFlagDefinition, unit: !" + std::to_string(cu_id_) + ")");
    return id;
}

std::uint32_t DwarfBuilder::lexical_file(std::uint32_t subprogram_id, std::uint32_t file_id) {
    const auto sp_it = subprogram_files_.find(subprogram_id);
    if (sp_it != subprogram_files_.end() && sp_it->second == file_id) return subprogram_id;
    const auto key = std::make_pair(subprogram_id, file_id);
    if (const auto it = lexical_files_.find(key); it != lexical_files_.end()) return it->second;
    const std::uint32_t id = alloc_id();
    lexical_files_.emplace(key, id);
    records_.emplace_back(
        id,
        "!DILexicalBlockFile(scope: !" + std::to_string(subprogram_id) +
            ", file: !" + std::to_string(file_id) + ", discriminator: 0)");
    return id;
}

std::uint32_t DwarfBuilder::location(std::uint32_t subprogram_id, std::string_view path, int line, int column) {
    const std::uint32_t file_id = file(path);
    const std::uint32_t scope_id = lexical_file(subprogram_id, file_id);
    const int safe_line = line > 0 ? line : 1;
    const int safe_col = column > 0 ? column : 1;
    const auto key = std::make_tuple(scope_id, safe_line, safe_col);
    if (const auto it = locations_.find(key); it != locations_.end()) return it->second;
    const std::uint32_t id = alloc_id();
    locations_.emplace(key, id);
    records_.emplace_back(
        id,
        "!DILocation(line: " + std::to_string(safe_line) +
            ", column: " + std::to_string(safe_col) +
            ", scope: !" + std::to_string(scope_id) + ")");
    return id;
}

void DwarfBuilder::emit(std::ostream& out) const {
    out << "\n!llvm.dbg.cu = !{!" << cu_id_ << "}\n"
        << "!llvm.module.flags = !{!" << dwarf_ver_id_ << ", !" << debug_ver_id_ << "}\n";
    for (const auto& [id, text] : records_) {
        out << '!' << id << " = " << text << '\n';
    }
}

} // namespace salus::mir::llvm_detail

namespace salus::mir {
namespace {

bool is_valid_target_triple_chars(std::string_view triple) {
    if (triple.empty() || triple.find("..") != std::string_view::npos) return false;
    for (const char ch : triple) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';
        if (!ok) return false;
    }
    return true;
}

bool is_unsupported_windows_target(std::string_view triple) {
    std::string lower;
    lower.reserve(triple.size());
    for (const char ch : triple) {
        if (ch >= 'A' && ch <= 'Z') lower.push_back(static_cast<char>(ch - 'A' + 'a'));
        else lower.push_back(ch);
    }
    return lower.find("windows") != std::string::npos ||
           lower.find("mingw") != std::string::npos ||
           lower.find("msvc") != std::string::npos ||
           lower.find("win32") != std::string::npos ||
           lower.find("cygwin") != std::string::npos;
}

} // namespace

void validate_target_triple(std::string_view target_triple) {
    if (target_triple.empty()) return;
    if (!is_valid_target_triple_chars(target_triple)) {
        throw std::runtime_error("invalid target triple: " + std::string(target_triple));
    }
    if (is_unsupported_windows_target(target_triple)) {
        throw std::runtime_error(
            "unsupported target triple '" + std::string(target_triple) +
            "': Windows targets are not supported in Salus v0.x/v1 (POSIX-only targets: "
            "x86_64-unknown-linux-gnu, aarch64-unknown-linux-gnu, aarch64-apple-darwin; see ADR-013)");
    }
}

} // namespace salus::mir
