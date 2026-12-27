#pragma once

#include "mir.hpp"

#include <cstdint>
#include <map>
#include <ostream>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace salus::mir::llvm_detail {

inline constexpr std::string_view kTextHeader = "{ i64, ptr, i64 }";
inline constexpr std::string_view kFormatSlot = "%fmt";
inline constexpr std::string_view kPointType = "[3 x double]";
inline constexpr std::string_view kHexDigits = "0123456789ABCDEF";
inline constexpr std::string_view kDropHit = "@salus.drop_hit";
inline constexpr std::string_view kEntryThunk = "@salus.entry";
inline constexpr std::string_view kPersonality = "@__gxx_personality_v0";
inline constexpr std::string_view kResultUnitShim = "@salus.result_unit";

[[noreturn]] void invalid(const std::string& what);
std::string llvm_type(Type type);
bool is_array(Type type);
bool is_text_like(Type type);
std::string task_symbol(std::size_t index);
std::string coro_frame_type(Index index);
std::string coro_new_symbol(Index index);
std::string coro_poll_symbol(Index index);
std::string coro_task_symbol(Index index);
std::string escape_bytes(std::string_view bytes);
std::string double_bits(double value);
std::string float32_bits(float value);
std::string function_symbol(Index index);
std::string destructor_symbol(Index function);
std::string slot_name(Index slot);
std::string pc_label(Index pc);
bool is_arithmetic(std::string_view op);
std::string position_args(Position pos);

// Deduplicated private immutable byte arrays and static text headers.
class ConstantPool {
public:
    std::string bytes(const std::string& data);
    std::string c_string(std::string_view data);
    std::string text(const std::string& data);
    void emit(std::ostream& out, std::string_view bytes_section = {}) const;

private:
    std::size_t intern(const std::string& data);

    std::map<std::string, std::size_t> ids_;
    std::vector<std::string> entries_;
    std::set<std::size_t> text_headers_;
};

// Tracks external runtime symbols referenced by emitted LLVM IR.
struct RuntimeUse {
    bool write_i32 = false;
    bool write_i32_quantity = false;
    bool write_u32 = false;
    bool write_u64 = false;
    bool write_char = false;
    bool write_i64 = false;
    bool write_i64_quantity = false;
    bool duration_from_seconds = false;
    bool write_range = false;
    bool write_f64 = false;
    bool write_f32 = false;
    bool write_quantity = false;
    bool write_bool = false;
    bool write_text = false;
    bool audit = false;
    bool audit_event = false;
    bool audit_validate = false;
    bool text_equal = false;
    bool assume = false;
    bool memmove = false;
    bool ffi_fenv = false;
    bool fail = false;
    bool hit = false;
    bool hit_at = false;
    std::set<std::uint32_t> drop_hit_files;
    bool result_unit = false;
    bool result_i32 = false;
    bool fabs = false;
    bool minimum = false;
    bool maximum = false;
    bool array_new = false;
    bool array_at = false;
    bool array_retain = false;
    bool array_release = false;
    bool array_for_write = false;
    bool array_slice = false;
    bool owned_new = false;
    bool owned_cell = false;
    bool owned_tag = false;
    bool owned_drop = false;
    bool owned_assign = false;
    bool owned_clone_copy = false;
    bool unboxed_dtor = false;
    bool object_slice = false;
    bool arc = false;
    bool vector_len = false;
    bool vector_append = false;
    bool vector_erase = false;
    bool vector_swap_erase = false;
    bool vector_retain = false;
    bool raise = false;
    bool check_call = false;
    bool check_call_fail = false;
    bool try_main = false;
    bool personality = false;
    bool channel_new = false;
    bool scope_open = false;
    bool scope_join = false;
    bool channel_send = false;
    bool channel_receive = false;
    bool args_new = false;
    bool args_cell = false;
    bool args_keep_array = false;
    bool args_keep_owned = false;
    bool chan_box = false;
    bool channel_send_box = false;
    bool channel_recv_box = false;
    bool coro_req_send_box = false;
    bool coro_req_recv_box = false;
    bool sync_mutex = false;
    bool sync_rwlock = false;
    bool sync_guard = false;
    bool task_spawn = false;
    bool task_supervise = false;
    bool job_spawn = false;
    bool job_spawn_ahead = false;
    bool job_poll = false;
    bool job_next = false;
    bool tasks_main = false;
    bool tasks_main_path = false;
    bool tasks_main_pinned = false;
    bool tasks_main_sources = false;
    bool tasks_main_located = false;
    bool tasks_main_native = false;
    bool native_main = false;
    bool tasks_main_native_result = false;
    bool native_main_result = false;
    bool tasks_main_result = false;
    bool tasks_main_result_release = false;
    bool native_main_release = false;
    bool native_main_result_release = false;
    bool release_harden = false;
    bool release_harden_anti_attach = false;
    bool result_checked = false;
    bool located = false;
    bool timed_open = false;
    bool scope_close = false;
    bool scope_expired = false;
    bool task_cancelled = false;
    bool clock_now = false;
    bool sleep_until = false;
    bool atomic_new = false;
    bool atomic_load = false;
    bool atomic_store = false;
    bool hypot3 = false;
    bool write_point = false;
    bool text_retain = false;
    bool text_release = false;
    bool format_new = false;
    bool format_append = false;
    bool args_keep_text = false;
    bool live_call = false;
    bool live_task_options = false;
    bool live_set_args = false;
    bool read_line = false;
    bool text_field = false;
    bool text_field_count = false;
    bool text_byte_len = false;
    bool text_contains_only = false;
    bool text_trim = false;
    bool text_contains = false;
    bool text_starts_with = false;
    bool text_ends_with = false;
    bool text_replace = false;
    bool text_byte_at = false;
    bool text_slice = false;
    bool text_index_of = false;
    bool text_parse_int_ok = false;
    bool text_valid_code = false;
    bool text_parse_int_value = false;
    bool i32_checked_convert = false;
    bool i64_checked_convert = false;
    bool i32_round_convert = false;
    bool i64_round_convert = false;
    bool text_cstr = false;
    bool text_from_cstr = false;
    bool secret_ops = false;
    bool secret_cstr = false;
    bool patient_id_ops = false;
    bool audit_checkpoint_c = false;
    bool coro_core = false;
    bool coro_req_send = false;
    bool coro_req_recv = false;
    bool coro_req_join = false;
    bool coro_req_close = false;
    bool coro_req_spawn = false;
    bool coro_req_spawn_job = false;
    bool coro_req_next_job = false;
    bool coro_req_sleep = false;
    bool coro_req_load = false;
    bool coro_req_store = false;
    bool coro_live_io = false;
    bool coro_supervise = false;

    std::string task(std::string_view declaration) const;
    void emit(std::ostream& out) const;
    bool needs_runtime() const;
};

// Emits LLVM LineTablesOnly DWARF debug metadata (!DICompileUnit, !DIFile,
// !DISubprogram, !DILexicalBlockFile, !DILocation) mapping native machine code
// back to .sal source files and lines.
class DwarfBuilder {
public:
    explicit DwarfBuilder(std::string_view primary_source);

    std::uint32_t file(std::string_view path);
    std::uint32_t subprogram(std::string_view name, std::string_view linkage_name,
                             std::string_view path, int line);
    std::uint32_t location(std::uint32_t subprogram_id, std::string_view path, int line, int column);
    void emit(std::ostream& out) const;

private:
    std::uint32_t alloc_id() { return next_id_++; }
    std::uint32_t lexical_file(std::uint32_t subprogram_id, std::uint32_t file_id);

    std::uint32_t next_id_ = 0;
    std::uint32_t cu_id_ = 0;
    std::uint32_t primary_file_id_ = 0;
    std::uint32_t dwarf_ver_id_ = 0;
    std::uint32_t debug_ver_id_ = 0;
    std::uint32_t sub_type_id_ = 0;

    std::map<std::string, std::uint32_t> files_;
    std::map<std::uint32_t, std::uint32_t> subprogram_files_;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> lexical_files_;
    std::map<std::tuple<std::uint32_t, int, int>, std::uint32_t> locations_;
    std::vector<std::pair<std::uint32_t, std::string>> records_;
};

} // namespace salus::mir::llvm_detail
