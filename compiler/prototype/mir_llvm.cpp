// Textual LLVM IR (opaque pointers, LLVM 16+) generator for the Salus MIR.
//
// Every MIR slot becomes an entry-block alloca; every MIR instruction that is
// a jump target (or follows a terminator) starts a basic block named `pcN`.
// Runtime checks branch to small failure blocks that report through the C ABI
// runtime. Observation hooks (hits and results) are emitted, and declared,
// only when requested.
//
// Copy arrays are opaque reference-counted runtime handles (`ptr`). Every
// copy-array frame slot owns one counted reference (or null). Constructors
// and array-returning calls hand an owned reference to their destination;
// values read from slots or cells are borrowed and retained before being
// stored. Functions with copy-array slots return through a shared `exit`
// block that releases every frame reference after the (retained) return value
// is saved.
//
// Modules declaring structures additionally use move-only owned objects
// (structs and arrays reaching a struct) through the salus_owned_* ABI, and
// Salus panics become C++ exceptions (salus_raise). Every potentially
// throwing call in a function holding resources is an `invoke` whose unwind
// edge reaches one shared cleanup landing pad that drops live owners in
// reverse allocation order (protected result last), releases copy arrays and
// resumes. Scalar-only modules keep the original salus_fail fast path.
//
// Modules using the cooperative scheduler (module.tasks) also take the
// exception-based panic path. Channels and task scopes are session-scoped
// opaque i32 handles managed by the C ABI runtime. Each spawn target gets one
// callback `void (ptr box)` that unpacks the typed arguments stored by the
// parent and calls the lowered target at depth 1. The native entry point then
// hands a parameterless root thunk to salus_tasks_main, which owns the
// schedule, the task hit hook and the final result hook.
//
// Timed scopes, the virtual clock and atomic cells (opaque i32 handles) are
// plain C ABI calls; the shared scheduler records their hits and provides
// seq_cst ordering. Expiry and cancellation polls are nonthrowing and branch
// to their target when set, else continue in a fresh block. CancelReturn
// releases the frame's copy arrays and returns a zero value without the
// normal return hit.
//
// Spatial points are inline `[3 x double]` values (24 bytes, align 8) built
// and read with insertvalue/extractvalue; affine transforms are stateless i1
// markers (always false). Distance calls the C ABI salus_hypot3.
//
// Text, Phi and PatientId values are `ptr` handles to a runtime text header
// { i64 references, ptr bytes, i64 size }. Language literals are immortal
// constant headers (references = 0) over the pooled byte arrays. Modules
// using checked f-strings (Op::Format) may hold dynamic, reference-counted
// text: those modules take the exception-based panic path, and every text
// frame slot is counted exactly like a copy array (null-initialized, retained
// on borrowed stores, released at exit, cancellation and unwinding). Plain
// modules keep text as borrowed immortal literals with no retain/release.
// A format builds its result through salus_format_new/salus_format_append,
// passing the address of each checked operand slot with its static display
// kind; the builder is parked in a frame slot so unwinding releases it.
//
// The text builtins io::read_line and text::field also produce owned dynamic
// text, so they enable the same counted-text discipline as Op::Format. Their
// operands are exactly str slots (protected text is never accepted), loaded
// left to right and borrowed for the duration of the C ABI call. read_line
// returns null on failure and the call site raises the runtime panic.

#include "mir.hpp"
#include "schedule_path.hpp"
#include "replay_fingerprint.hpp"
#include "native_cell.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <map>
#include <ostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace salus::mir {

namespace {

constexpr std::string_view kTextHeader = "{ i64, ptr, i64 }"; // references, bytes, size
constexpr std::string_view kFormatSlot = "%fmt";
constexpr std::string_view kPointType = "[3 x double]";
constexpr std::string_view kHexDigits = "0123456789ABCDEF";
constexpr std::string_view kDropHit = "@salus.drop_hit";
constexpr std::string_view kEntryThunk = "@salus.entry";
constexpr std::string_view kPersonality = "@__gxx_personality_v0";
constexpr std::string_view kResultUnitShim = "@salus.result_unit";

[[noreturn]] void invalid(const std::string& what) {
    throw std::logic_error("emit_llvm: " + what);
}

std::string llvm_type(Type type) {
    switch (type.kind) {
    case Type::Unit: return "void";
    case Type::I32: return "i32";
    case Type::Range: return "[3 x i64]";
    case Type::F64: return "double";
    case Type::Bool: return "i1";
    case Type::Text:
    case Type::Phi:
    case Type::PatientId: return "ptr"; // Text header handle.
    case Type::Array: return "ptr";
    case Type::Struct: return "ptr";
    case Type::Channel:
    case Type::TaskScope:
    case Type::Atomic: return "i32";
    case Type::PointLps:
    case Type::PointRas: return std::string(kPointType);
    case Type::AffineLpsRas:
    case Type::AffineRasLps: return "i1";       // Stateless marker, always false.
    }
    invalid("unknown type");
}

bool is_array(Type type) {
    return type.kind == Type::Array;
}

bool is_text_like(Type type) {
    return type == Type::Text || type == Type::Phi || type == Type::PatientId;
}

std::string task_symbol(std::size_t index) {
    return "@salus.task." + std::to_string(index);
}

// Bytes inside an LLVM c"..." literal: printable ASCII except quote and
// backslash verbatim, everything else as a two-digit hex escape.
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

// Exact IEEE-754 bit pattern, preserving signed zero.
std::string double_bits(double value) {
    const auto bits = std::bit_cast<std::uint64_t>(value);
    std::string out = "0x";
    for (int shift = 60; shift >= 0; shift -= 4) {
        out += kHexDigits[(bits >> shift) & 0xF];
    }
    return out;
}

std::string function_symbol(Index index) {
    return "@salus.fn." + std::to_string(index);
}

std::string destructor_symbol(Index function) {
    return "@salus.dtor." + std::to_string(function);
}

std::string slot_name(Index slot) {
    return "%s" + std::to_string(slot);
}

std::string pc_label(Index pc) {
    return "pc" + std::to_string(pc);
}

bool is_arithmetic(std::string_view op) {
    return op == "+" || op == "-" || op == "*" || op == "/";
}

std::string position_args(Position pos) {
    return "i32 " + std::to_string(pos.line) + ", i32 " + std::to_string(pos.column);
}

// Private immutable byte arrays, deduplicated and numbered in first-use order.
class ConstantPool {
public:
    std::string bytes(const std::string& data) {
        return "@.str." + std::to_string(intern(data));
    }

    std::string c_string(std::string_view data) {
        std::string terminated(data);
        terminated.push_back('\0');
        return bytes(terminated);
    }

    // One immortal text header (references = 0) per unique language string,
    // pointing at the pooled bytes.
    std::string text(const std::string& data) {
        const auto index = intern(data);
        text_headers_.insert(index);
        return "@.text." + std::to_string(index);
    }

    void emit(std::ostream& out) const {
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
            out << ", align 1\n";
        }
        if (!entries_.empty()) {
            out << '\n';
        }
    }

private:
    std::size_t intern(const std::string& data) {
        const auto [it, inserted] = ids_.try_emplace(data, entries_.size());
        if (inserted) entries_.push_back(data);
        return it->second;
    }

    std::map<std::string, std::size_t> ids_;
    std::vector<std::string> entries_;
    std::set<std::size_t> text_headers_;
};

// Which external functions the generated code actually references.
struct RuntimeUse {
    bool write_i32 = false;
    bool write_range = false;
    bool write_f64 = false;
    bool write_quantity = false;
    bool write_bool = false;
    bool write_text = false;
    bool audit = false;
    bool text_equal = false;
    bool fail = false;
    bool hit = false;
    bool result_unit = false;
    bool result_i32 = false;
    bool fabs = false;
    bool array_new = false;
    bool array_at = false;
    bool array_retain = false;
    bool array_release = false;
    bool owned_new = false;
    bool owned_cell = false;
    bool owned_tag = false;
    bool owned_drop = false;
    bool raise = false;
    bool check_call = false;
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
    bool task_spawn = false;
    bool job_spawn = false;
    bool job_spawn_ahead = false;
    bool job_poll = false;
    bool job_next = false;
    bool tasks_main = false;
    bool tasks_main_path = false;
    bool tasks_main_pinned = false;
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
    bool read_line = false;
    bool text_field = false;
    bool text_field_count = false;
    bool text_byte_len = false;
    bool text_contains_only = false;

    void emit(std::ostream& out) const {
        const std::pair<bool, std::string_view> declarations[] = {
            {write_i32, "declare void @salus_write_i32(i32)"},
            {write_range, "declare void @salus_write_range(ptr)"},
            {write_f64, "declare void @salus_write_f64(double)"},
            {write_quantity, "declare void @salus_write_quantity(double, ptr, i64)"},
            {write_bool, "declare void @salus_write_bool(i32)"},
            {write_text, "declare void @salus_write_text(ptr, i64)"},
            {audit, "declare void @salus_audit(ptr, i64)"},
            {text_equal, "declare i32 @salus_text_equal(ptr, i64, ptr, i64)"},
            {fail, "declare void @salus_fail(ptr, i32, i32, ptr) noreturn"},
            {hit, "declare void @salus_hit(ptr, i32, i32)"},
            {result_unit, "declare void @salus_result_unit()"},
            {result_i32, "declare void @salus_result_i32(i32)"},
            {fabs, "declare double @llvm.fabs.f64(double)"},
            {array_new, "declare ptr @salus_array_new(i32, i32)"},
            {array_at, "declare ptr @salus_array_at(ptr, i32)"},
            {array_retain, "declare void @salus_array_retain(ptr)"},
            {array_release, "declare void @salus_array_release(ptr)"},
            {owned_new, "declare ptr @salus_owned_new(i32, ptr, ptr, i32, i32)"},
            {owned_cell, "declare ptr @salus_owned_cell(ptr, i32)"},
            {owned_tag, "declare void @salus_owned_tag(ptr, i32, i32)"},
            {owned_drop, "declare void @salus_owned_drop(ptr, i32)"},
            {raise, "declare void @salus_raise(ptr, i32, i32, ptr) noreturn"},
            {check_call, "declare void @salus_check_call(i32, ptr, ptr, i32, i32)"},
            {try_main, "declare i32 @salus_try_main(ptr)"},
            {personality, "declare i32 @__gxx_personality_v0(...)"},
            {channel_new, "declare i32 @salus_channel_new(i32, i32, i32)"},
            {scope_open, "declare i32 @salus_scope_open(i32, i32)"},
            {scope_join, "declare void @salus_scope_join(i32, i32, i32)"},
            {channel_send, "declare void @salus_channel_send(i32, i32, i32, i32)"},
            {channel_receive, "declare i32 @salus_channel_receive(i32, i32, i32)"},
            {args_new, "declare ptr @salus_args_new(i32)"},
            {args_cell, "declare ptr @salus_args_cell(ptr, i32)"},
            {args_keep_array, "declare void @salus_args_keep_array(ptr, i32, ptr)"},
            {task_spawn, "declare void @salus_task_spawn(i32, ptr, ptr, i32, i32)"},
            {job_spawn, "declare void @salus_job_spawn(i32, ptr, ptr, i32, i32, i32)"},
            {job_spawn_ahead, "declare void @salus_job_spawn_ahead(i32, ptr, ptr, i32, i32, i32)"},
            {job_poll, "declare void @salus_job_poll()"},
            {job_next, "declare i32 @salus_job_next(i32, i32, i32)"},
            {tasks_main, "declare i32 @salus_tasks_main(i32, ptr, ptr, ptr, i32, i32, i32, i32, ptr, ptr)"},
            {tasks_main_path, "declare i32 @salus_tasks_main_path(i32, ptr, ptr, ptr, i32, i32, i32, i32, ptr, ptr, ptr)"},
            {tasks_main_pinned, "declare i32 @salus_tasks_main_pinned(i32, ptr, ptr, ptr, i32, i32, i32, i32, ptr, ptr, ptr, ptr)"},
            {timed_open, "declare i32 @salus_timed_open(i32, i32, i32)"},
            {scope_close, "declare i32 @salus_scope_close(i32, i32, i32)"},
            {scope_expired, "declare i32 @salus_scope_expired(i32)"},
            {task_cancelled, "declare i32 @salus_task_cancelled()"},
            {clock_now, "declare i32 @salus_clock_now(i32, i32)"},
            {sleep_until, "declare void @salus_sleep_until(i32, i32, i32)"},
            {atomic_new, "declare i32 @salus_atomic_new(i32, i32, i32)"},
            {atomic_load, "declare i32 @salus_atomic_load(i32, i32, i32)"},
            {atomic_store, "declare void @salus_atomic_store(i32, i32, i32, i32)"},
            {hypot3, "declare double @salus_hypot3(double, double, double)"},
            {write_point, "declare void @salus_write_point(double, double, double, ptr, i64)"},
            {text_retain, "declare void @salus_text_retain(ptr)"},
            {text_release, "declare void @salus_text_release(ptr)"},
            {format_new, "declare ptr @salus_format_new()"},
            {format_append, "declare void @salus_format_append(ptr, i32, ptr, ptr, i64)"},
            {args_keep_text, "declare void @salus_args_keep_text(ptr, i32, ptr)"},
            {read_line, "declare ptr @salus_read_line()"},
            {text_field, "declare ptr @salus_text_field(ptr, ptr, i32)"},
            {text_field_count, "declare i32 @salus_text_field_count(ptr, ptr)"},
            {text_byte_len, "declare i32 @salus_text_byte_len(ptr)"},
            {text_contains_only, "declare i32 @salus_text_contains_only(ptr, ptr)"},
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
};

struct Context {
    const Module& module;
    std::string_view source;
    bool hits;
    bool owning; // Structures, tasks or dynamically formatted text require unwinding.
    bool dynamic_text;
    ConstantPool& pool;
    RuntimeUse& runtime;
    const std::vector<bool>& ahead_kernels;
    // LLVM function attributes precede the optional personality clause.
    std::string_view attributes;
};

// A user destructor can halt the process on double panic. Defer its entire calling
// chain until its logical turn. Only drop-free job kernels and their helpers need polls.
std::vector<bool> ahead_kernels(const Module& module, std::vector<Index> job_targets) {
    const auto count = module.functions.size();
    std::vector<bool> eligible(count, false);
    if (job_targets.empty()) return eligible;
    std::vector<std::vector<Index>> callers(count);
    std::vector<bool> ordered(count, false);
    std::vector<Index> work;
    for (Index i = 0; i < count; ++i) {
        const auto& fn = module.functions[i];
        for (const auto& ins : fn.code)
            if (ins.op == Op::Call) callers.at(ins.target).push_back(i);
        if (std::any_of(fn.slots.begin(), fn.slots.end(), [&](Type type) { return module.owns(type); })) {
            ordered[i] = true;
            work.push_back(i);
        }
    }
    while (!work.empty()) {
        const auto id = work.back();
        work.pop_back();
        for (auto caller : callers[id]) {
            if (ordered[caller]) continue;
            ordered[caller] = true;
            work.push_back(caller);
        }
    }
    while (!job_targets.empty()) {
        const auto id = job_targets.back();
        job_targets.pop_back();
        if (ordered.at(id) || eligible[id]) continue;
        eligible[id] = true;
        for (const auto& ins : module.functions[id].code)
            if (ins.op == Op::Call) job_targets.push_back(ins.target);
    }
    return eligible;
}

const ArrayShape& shape_of(const Module& module, Type type) {
    if (!is_array(type)) {
        invalid("expected an array type");
    }
    if (type.shape >= module.arrays.size()) {
        invalid("array shape index out of range");
    }
    const ArrayShape& shape = module.arrays[type.shape];
    if (shape.length < 0) {
        invalid("negative array length");
    }
    if (shape.element.kind == Type::Unit) {
        invalid("array of unit elements");
    }
    return shape;
}

const StructShape& structure_of(const Module& module, Type type) {
    if (type.kind != Type::Struct) {
        invalid("expected a struct type");
    }
    if (type.shape >= module.structures.size()) {
        invalid("struct shape index out of range");
    }
    return module.structures[type.shape];
}

class FunctionEmitter {
public:
    FunctionEmitter(const Context& context, Index index, std::ostream& out)
        : ctx_(context), fn_(context.module.functions[index]), index_(index), out_(out) {}

    void emit() {
        if (fn_.parameters > fn_.slots.size()) {
            invalid("function has more parameters than slots");
        }
        if (is_array(fn_.result)) {
            shape_of(ctx_.module, fn_.result);
        }
        if (fn_.result.kind == Type::Struct) {
            structure_of(ctx_.module, fn_.result);
        }
        for (Type type : fn_.slots) {
            if (is_counted(type)) has_counted_slots_ = true;
        }
        for (const Instruction& ins : fn_.code) {
            if (ins.op == Op::Format) format_slot_ = true;
        }
        if (format_slot_) has_counted_slots_ = true;
        cleanup_ = ctx_.owning && (has_counted_slots_ || !fn_.owners.empty());
        if (cleanup_) {
            ctx_.runtime.personality = true;
        }

        out_ << "define internal " << llvm_type(fn_.result) << ' ' << function_symbol(index_)
             << "(i32 %depth";
        for (Index p = 0; p < fn_.parameters; ++p) {
            if (fn_.slots[p] == Type::Unit) {
                invalid("unit parameter");
            }
            out_ << ", " << llvm_type(fn_.slots[p]) << " %p" << p;
        }
        out_ << ')' << ctx_.attributes;
        if (cleanup_) {
            out_ << " personality ptr " << kPersonality;
        }
        out_ << " {\nentry:\n";
        for (Index s = 0; s < fn_.slots.size(); ++s) {
            if (fn_.slots[s] != Type::Unit) {
                line(slot_name(s) + " = alloca " + llvm_type(fn_.slots[s]));
            }
        }
        if (format_slot_) {
            line(std::string(kFormatSlot) + " = alloca ptr");
        }
        if (has_counted_slots_ && fn_.result != Type::Unit) {
            line("%retval = alloca " + llvm_type(fn_.result));
        }
        for (Index s = fn_.parameters; s < fn_.slots.size(); ++s) {
            if (is_counted(fn_.slots[s]) || owns_type(fn_.slots[s])) {
                line("store ptr null, ptr " + slot_name(s));
            }
        }
        if (format_slot_) {
            line("store ptr null, ptr " + std::string(kFormatSlot));
        }
        for (Index p = 0; p < fn_.parameters; ++p) {
            const std::string param = "%p" + std::to_string(p);
            if (is_counted(fn_.slots[p])) {
                retain(param, fn_.slots[p]); // Arguments arrive borrowed.
            }
            line("store " + llvm_type(fn_.slots[p]) + ' ' + param + ", ptr " + slot_name(p));
        }
        open_ = true;

        find_leaders();
        for (Index pc = 0; pc < fn_.code.size(); ++pc) {
            if (leader_[pc] || !open_) {
                if (open_) {
                    line("br label %" + pc_label(pc));
                }
                out_ << pc_label(pc) << ":\n";
                open_ = true;
            }
            if (job_poll_[pc]) {
                ctx_.runtime.job_poll = true;
                throwing_call("void", "@salus_job_poll", "");
            }
            instruction(fn_.code[pc]);
        }
        if (open_) {
            line("unreachable");
        }
        if (exit_used_) {
            emit_exit();
        }
        if (lpad_used_) {
            emit_landing_pad();
        }
        out_ << "}\n\n";
    }

private:
    const Context& ctx_;
    const Function& fn_;
    Index index_;
    std::ostream& out_;
    unsigned next_temp_ = 0;
    unsigned next_label_ = 0;
    bool open_ = false;
    bool has_counted_slots_ = false; // Any counted frame reference (copy arrays, dynamic text, builder).
    bool format_slot_ = false;     // %fmt parks the format builder under construction.
    bool exit_used_ = false;
    bool cleanup_ = false;   // Throwing calls are invokes unwinding to %lpad.
    bool lpad_used_ = false;
    std::vector<bool> leader_;
    std::vector<bool> job_poll_;

    void line(const std::string& text) { out_ << "  " << text << '\n'; }

    std::string temp() { return "%t" + std::to_string(next_temp_++); }

    std::string fresh_label() { return "b" + std::to_string(next_label_++); }

    void start_block(const std::string& label) {
        out_ << label << ":\n";
        open_ = true;
    }

    bool owns_type(Type type) const { return ctx_.module.owns(type); }

    bool is_copy_array(Type type) const { return is_array(type) && !owns_type(type); }

    // Dynamic text only exists in modules using Op::Format, Op::ReadLine or Op::TextField.
    bool is_counted_text(Type type) const { return ctx_.dynamic_text && is_text_like(type); }

    // Frame values holding one counted runtime reference (or null).
    bool is_counted(Type type) const { return is_copy_array(type) || is_counted_text(type); }

    void find_leaders() {
        leader_.assign(fn_.code.size(), false);
        job_poll_.assign(fn_.code.size(), false);
        if (!leader_.empty()) {
            leader_[0] = true;
        }
        const auto mark = [this](Index target, Index pc) {
            if (target >= fn_.code.size()) {
                invalid("control-flow target out of range");
            }
            leader_[target] = true;
            if (target <= pc && ctx_.ahead_kernels[index_]) job_poll_[target] = true;
        };
        for (Index pc = 0; pc < fn_.code.size(); ++pc) {
            const auto& ins = fn_.code[pc];
            // A recursive computation can outlive the scope without a single backward jump.
            if (ins.op == Op::Call && ctx_.ahead_kernels[index_]) job_poll_[0] = true;
            if (ins.op == Op::Branch) {
                mark(ins.target, pc);
                mark(ins.otherwise, pc);
            } else if (ins.op == Op::Jump || ins.op == Op::JumpExpired || ins.op == Op::JumpCancelled) {
                mark(ins.target, pc); // Conditional jumps fall through into a fresh block.
            }
        }
    }

    Type slot_type(Index slot) const {
        if (slot >= fn_.slots.size()) {
            invalid("slot index out of range");
        }
        return fn_.slots[slot];
    }

    Index arg(const Instruction& ins, std::size_t k) const {
        if (k >= ins.args.size()) {
            invalid("missing instruction operand");
        }
        const Index slot = ins.args[k];
        if (slot == none || slot_type(slot) == Type::Unit) {
            invalid("operand has no value slot");
        }
        return slot;
    }

    std::string load(Index slot) {
        const std::string value = temp();
        line(value + " = load " + llvm_type(slot_type(slot)) + ", ptr " + slot_name(slot));
        return value;
    }

    void store(Index dst, Type type, const std::string& value) {
        if (dst == none) {
            return;
        }
        if (slot_type(dst) != type) {
            invalid("destination slot type mismatch");
        }
        line("store " + llvm_type(type) + ' ' + value + ", ptr " + slot_name(dst));
    }

    void clear(Index slot) {
        line("store ptr null, ptr " + slot_name(slot));
    }

    void retain(const std::string& handle, Type type) {
        if (is_counted_text(type)) {
            ctx_.runtime.text_retain = true;
            line("call void @salus_text_retain(ptr " + handle + ")");
            return;
        }
        if (!is_copy_array(type)) invalid("retain of an uncounted value");
        ctx_.runtime.array_retain = true;
        line("call void @salus_array_retain(ptr " + handle + ")");
    }

    void release(const std::string& handle, Type type) {
        if (is_counted_text(type)) {
            ctx_.runtime.text_release = true;
            line("call void @salus_text_release(ptr " + handle + ")");
            return;
        }
        if (!is_copy_array(type)) invalid("release of an uncounted value");
        ctx_.runtime.array_release = true;
        line("call void @salus_array_release(ptr " + handle + ")");
    }

    // Emits a call that may raise a Salus panic. In a function holding
    // resources it becomes an invoke unwinding to the frame cleanup pad and
    // the emission continues in the fresh normal-return block. Returns the
    // result value name (empty for void).
    std::string throwing_call(const std::string& result_type, std::string_view callee,
                              const std::string& arguments) {
        std::string result;
        std::string prefix;
        if (result_type != "void") {
            result = temp();
            prefix = result + " = ";
        }
        const std::string target = result_type + ' ' + std::string(callee) + '(' + arguments + ')';
        if (!cleanup_) {
            line(prefix + "call " + target);
            return result;
        }
        lpad_used_ = true;
        const std::string next = fresh_label();
        line(prefix + "invoke " + target + " to label %" + next + " unwind label %lpad");
        start_block(next);
        return result;
    }

    // Destroys an owned object (null is silent) on the normal path.
    void drop_owned(const std::string& handle) {
        ctx_.runtime.owned_drop = true;
        throwing_call("void", "@salus_owned_drop", "ptr " + handle + ", i32 %depth");
    }

    // Stores a value of any type. Copy-array values replace the slot's
    // counted reference: borrowed values are retained first, owned ones
    // transferred, and the previous reference is released afterwards.
    void assign(Index dst, Type type, const std::string& value, bool owned) {
        if (!is_counted(type)) {
            store(dst, type, value);
            return;
        }
        if (dst == none) {
            if (owned) {
                release(value, type);
            }
            return;
        }
        if (slot_type(dst) != type) {
            invalid("destination slot type mismatch");
        }
        if (!owned) {
            retain(value, type);
        }
        const std::string old = temp();
        line(old + " = load ptr, ptr " + slot_name(dst));
        line("store ptr " + value + ", ptr " + slot_name(dst));
        release(old, type);
    }

    // Places a freshly produced owned object into its destination, or drops
    // it when the result is discarded.
    void place_owned(Index dst, Type type, const std::string& handle) {
        if (dst == none) {
            drop_owned(handle);
            return;
        }
        store(dst, type, handle);
    }

    std::pair<std::string, std::string> text_parts(const std::string& text) {
        const std::string data_field = temp();
        const std::string data = temp();
        const std::string size_field = temp();
        const std::string size = temp();
        const std::string header(kTextHeader);
        line(data_field + " = getelementptr inbounds " + header + ", ptr " + text + ", i32 0, i32 1");
        line(data + " = load ptr, ptr " + data_field);
        line(size_field + " = getelementptr inbounds " + header + ", ptr " + text + ", i32 0, i32 2");
        line(size + " = load i64, ptr " + size_field);
        return {data, size};
    }

    void hit(std::string_view point, Position pos) {
        if (!ctx_.hits) {
            return;
        }
        ctx_.runtime.hit = true;
        line("call void @salus_hit(ptr " + ctx_.pool.c_string(point) + ", " + position_args(pos) + ")");
    }

    void fail(Position pos, std::string_view message) {
        const std::string source = ctx_.pool.c_string(ctx_.source);
        const std::string text = ctx_.pool.c_string(message);
        const std::string arguments = "ptr " + source + ", " + position_args(pos) + ", ptr " + text;
        if (ctx_.owning) {
            ctx_.runtime.raise = true;
            throwing_call("void", "@salus_raise", arguments);
        } else {
            ctx_.runtime.fail = true;
            line("call void @salus_fail(" + arguments + ")");
        }
        line("unreachable");
        open_ = false;
    }

    // Continues in a fresh block when `ok` holds; otherwise reports and exits.
    void check(const std::string& ok, Position pos, std::string_view panic, std::string_view message) {
        const std::string pass = fresh_label();
        const std::string reject = fresh_label();
        line("br i1 " + ok + ", label %" + pass + ", label %" + reject);
        start_block(reject);
        if (!panic.empty()) {
            hit(panic, pos);
        }
        fail(pos, message);
        start_block(pass);
    }

    // Fails unless `value` is a finite f64.
    void require_finite(const std::string& value, Position pos, std::string_view message) {
        ctx_.runtime.fabs = true;
        const std::string magnitude = temp();
        const std::string finite = temp();
        line(magnitude + " = call double @llvm.fabs.f64(double " + value + ")");
        line(finite + " = fcmp olt double " + magnitude + ", " +
             double_bits(std::numeric_limits<double>::infinity()));
        check(finite, pos, "", message);
    }

    void instruction(const Instruction& ins) {
        switch (ins.op) {
        case Op::Integer:
            store(ins.dst, Type::I32, std::to_string(ins.integer));
            return;
        case Op::Float:
            if (!std::isfinite(ins.number)) {
                fail(ins.pos, "numeric overflow: the numeric literal is not a finite f64");
                return;
            }
            store(ins.dst, Type::F64, double_bits(ins.number));
            return;
        case Op::Boolean:
            store(ins.dst, Type::Bool, ins.integer != 0 ? "true" : "false");
            return;
        case Op::String:
            // Immortal literal header: ownership transfer is a no-op.
            assign(ins.dst, Type::Text, ctx_.pool.text(ins.text), true);
            return;
        case Op::Format:
            format(ins);
            return;
        case Op::ReadLine:
            text_call(ins, "@salus_read_line", ctx_.runtime.read_line, Type::Text, {});
            return;
        case Op::TextField:
            text_call(ins, "@salus_text_field", ctx_.runtime.text_field, Type::Text, {Type::Text, Type::Text, Type::I32});
            return;
        case Op::TextFieldCount:
            text_call(ins, "@salus_text_field_count", ctx_.runtime.text_field_count, Type::I32, {Type::Text, Type::Text});
            return;
        case Op::TextByteLen:
            text_call(ins, "@salus_text_byte_len", ctx_.runtime.text_byte_len, Type::I32, {Type::Text});
            return;
        case Op::TextContainsOnly:
            text_call(ins, "@salus_text_contains_only", ctx_.runtime.text_contains_only, Type::Bool, {Type::Text, Type::Text});
            return;
        case Op::Copy:
        case Op::Bind:
            copy(ins);
            return;
        case Op::Unary:
            unary(ins);
            return;
        case Op::Binary:
            binary(ins);
            return;
        case Op::ToFloat: {
            const Index src = arg(ins, 0);
            if (slot_type(src) != Type::I32) {
                invalid("ToFloat operand must be i32");
            }
            const std::string value = load(src);
            const std::string result = temp();
            line(result + " = sitofp i32 " + value + " to double");
            store(ins.dst, Type::F64, result);
            return;
        }
        case Op::Scale:
            scale(ins);
            return;
        case Op::Protect: {
            const Index src = arg(ins, 0);
            if (slot_type(src) != Type::Text) {
                invalid("Protect operand must be text");
            }
            assign(ins.dst, Type::Phi, load(src), false); // Shares the borrowed text.
            return;
        }
        case Op::MakeRange: case Op::RangeHasNext: case Op::RangeTake:
            range(ins);
            return;
        case Op::MakeArray:
        case Op::RepeatArray:
            make_array(ins);
            return;
        case Op::IndexArray: case Op::TakeElement:
            index_array(ins);
            return;
        case Op::MakeStruct:
            make_struct(ins);
            return;
        case Op::Field:
        case Op::TakeField:
            field(ins);
            return;
        case Op::Drop:
            drop(ins);
            return;
        case Op::ChannelNew:
            ctx_.runtime.channel_new = true;
            task_call(ins, "@salus_channel_new", Type::Channel, {Type::I32});
            return;
        case Op::Send:
            ctx_.runtime.channel_send = true;
            task_call(ins, "@salus_channel_send", Type::Unit, {Type::Channel, Type::I32});
            return;
        case Op::Receive:
            ctx_.runtime.channel_receive = true;
            task_call(ins, "@salus_channel_receive", Type::I32, {Type::Channel});
            return;
        case Op::ScopeOpen:
            ctx_.runtime.scope_open = true;
            task_call(ins, "@salus_scope_open", Type::TaskScope, {});
            return;
        case Op::ScopeJoin:
            ctx_.runtime.scope_join = true;
            task_call(ins, "@salus_scope_join", Type::Unit, {Type::TaskScope});
            return;
        case Op::NextJob:
            ctx_.runtime.job_next = true;
            task_call(ins, "@salus_job_next", Type::I32, {Type::TaskScope});
            return;
        case Op::TimedOpen:
            ctx_.runtime.timed_open = true;
            task_call(ins, "@salus_timed_open", Type::TaskScope, {Type::I32});
            return;
        case Op::ScopeClose:
            ctx_.runtime.scope_close = true;
            task_call(ins, "@salus_scope_close", Type::Bool, {Type::TaskScope});
            return;
        case Op::ClockNow:
            ctx_.runtime.clock_now = true;
            task_call(ins, "@salus_clock_now", Type::I32, {});
            return;
        case Op::SleepUntil:
            ctx_.runtime.sleep_until = true;
            task_call(ins, "@salus_sleep_until", Type::Unit, {Type::I32});
            return;
        case Op::AtomicNew:
            ctx_.runtime.atomic_new = true;
            task_call(ins, "@salus_atomic_new", Type::Atomic, {Type::I32});
            return;
        case Op::AtomicLoad:
            ctx_.runtime.atomic_load = true;
            task_call(ins, "@salus_atomic_load", Type::I32, {Type::Atomic});
            return;
        case Op::AtomicStore:
            ctx_.runtime.atomic_store = true;
            task_call(ins, "@salus_atomic_store", Type::Unit, {Type::Atomic, Type::I32});
            return;
        case Op::JumpExpired:
        case Op::JumpCancelled:
            poll_jump(ins);
            return;
        case Op::CancelReturn:
            cancel_return(ins);
            return;
        case Op::Spawn: case Op::SpawnJob:
            spawn(ins);
            return;
        case Op::MakePoint:
            make_point(ins);
            return;
        case Op::AffineFlip:
            affine_flip(ins);
            return;
        case Op::ApplyAffine:
            apply_affine(ins);
            return;
        case Op::Distance:
            distance(ins);
            return;
        case Op::Call:
            call(ins);
            return;
        case Op::Print:
            print(ins);
            return;
        case Op::Audit: {
            const Index src = arg(ins, 0);
            if (slot_type(src) != Type::Text) {
                invalid("Audit operand must be text");
            }
            const auto [data, size] = text_parts(load(src));
            ctx_.runtime.audit = true;
            line("call void @salus_audit(ptr " + data + ", i64 " + size + ")");
            return;
        }
        case Op::Guard:
            guard(ins);
            return;
        case Op::Branch:
            branch(ins);
            return;
        case Op::Jump:
            line("br label %" + pc_label(ins.target));
            open_ = false;
            return;
        case Op::Return:
            ret(ins);
            return;
        case Op::Unreachable:
            line("unreachable");
            open_ = false;
            return;
        case Op::Site: // Normal lowering never emits debug sites.
            invalid("debug-lowered MIR cannot be compiled");
        }
        invalid("unknown instruction");
    }

    // Copy and Bind: copies for copyable values, moves (clearing the source)
    // for move-only ones.
    void copy(const Instruction& ins) {
        const Index src = arg(ins, 0);
        const Type type = slot_type(src);
        const std::string value = load(src);
        if (ins.op == Op::Bind) {
            hit("mir.bind", ins.pos);
        }
        if (!owns_type(type)) {
            assign(ins.dst, type, value, false);
            return;
        }
        if (ins.dst == src) {
            return;
        }
        clear(src);
        place_owned(ins.dst, type, value);
    }

    void unary(const Instruction& ins) {
        const Index src = arg(ins, 0);
        const Type type = slot_type(src);
        const std::string value = load(src);
        if (ins.text == "+" && (type == Type::I32 || type == Type::F64)) {
            store(ins.dst, type, value);
        } else if (ins.text == "-" && type == Type::I32) {
            const std::string ok = temp();
            line(ok + " = icmp ne i32 " + value + ", -2147483648");
            check(ok, ins.pos, "panic.integer-overflow", "i32 overflow in `-`");
            const std::string result = temp();
            line(result + " = sub i32 0, " + value);
            store(ins.dst, type, result);
        } else if (ins.text == "-" && type == Type::F64) {
            const std::string result = temp();
            line(result + " = fneg double " + value);
            store(ins.dst, type, result);
        } else if (ins.text == "!" && type == Type::Bool) {
            const std::string result = temp();
            line(result + " = xor i1 " + value + ", true");
            store(ins.dst, type, result);
        } else {
            invalid("unsupported unary operator `" + ins.text + "`");
        }
    }

    void binary(const Instruction& ins) {
        const Index left = arg(ins, 0);
        const Index right = arg(ins, 1);
        const Type type = slot_type(left);
        if (slot_type(right) != type) {
            invalid("binary operand types differ");
        }
        const std::string a = load(left);
        const std::string b = load(right);
        if (is_arithmetic(ins.text)) {
            hit("mir.arithmetic", ins.pos);
            if (type == Type::I32) {
                i32_arithmetic(ins, a, b);
            } else if (type == Type::F64) {
                f64_arithmetic(ins, a, b);
            } else {
                invalid("arithmetic on non-numeric operands");
            }
        } else if (is_comparison(ins.text)) {
            compare(ins, type, a, b);
        } else {
            invalid("unsupported binary operator `" + ins.text + "`");
        }
    }

    void i32_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
        const std::string overflow = "i32 overflow in `" + ins.text + "`";
        std::string result;
        if (ins.text == "/") {
            const std::string nonzero = temp();
            line(nonzero + " = icmp ne i32 " + b + ", 0");
            check(nonzero, ins.pos, "panic.integer-div-zero", "i32 division by zero");
            const std::string is_min = temp();
            const std::string is_neg_one = temp();
            const std::string both = temp();
            const std::string ok = temp();
            line(is_min + " = icmp eq i32 " + a + ", -2147483648");
            line(is_neg_one + " = icmp eq i32 " + b + ", -1");
            line(both + " = and i1 " + is_min + ", " + is_neg_one);
            line(ok + " = xor i1 " + both + ", true");
            check(ok, ins.pos, "panic.integer-overflow", overflow);
            result = temp();
            line(result + " = sdiv i32 " + a + ", " + b);
        } else {
            const std::string opcode = ins.text == "+" ? "add" : ins.text == "-" ? "sub" : "mul";
            const std::string wide_a = temp();
            const std::string wide_b = temp();
            const std::string wide = temp();
            line(wide_a + " = sext i32 " + a + " to i64");
            line(wide_b + " = sext i32 " + b + " to i64");
            line(wide + " = " + opcode + " nsw i64 " + wide_a + ", " + wide_b);
            result = temp();
            const std::string back = temp();
            const std::string ok = temp();
            line(result + " = trunc i64 " + wide + " to i32");
            line(back + " = sext i32 " + result + " to i64");
            line(ok + " = icmp eq i64 " + back + ", " + wide);
            check(ok, ins.pos, "panic.integer-overflow", overflow);
        }
        store(ins.dst, Type::I32, result);
    }

    void f64_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
        std::string opcode;
        if (ins.text == "/") {
            const std::string nonzero = temp();
            line(nonzero + " = fcmp une double " + b + ", " + double_bits(0.0));
            check(nonzero, ins.pos, "", "division by zero");
            opcode = "fdiv";
        } else {
            opcode = ins.text == "+" ? "fadd" : ins.text == "-" ? "fsub" : "fmul";
        }
        const std::string result = temp();
        line(result + " = " + opcode + " double " + a + ", " + b);
        require_finite(result, ins.pos, "numeric overflow: the result of `" + ins.text + "` is not a finite f64");
        store(ins.dst, Type::F64, result);
    }

    // Unit conversion: multiplies by the constant factor, then adds the affine
    // offset, no arithmetic hit. A factor of exactly 1 or an offset of exactly 0
    // is skipped, so a scale-only conversion keeps its single fmul and signed
    // zeros survive. The fmul and fadd carry no fast-math flags (in particular
    // no `contract`), and when both are present the rounded product makes a
    // volatile round trip through the destination slot (an entry-block alloca)
    // before the fadd. Even a driver forcing -ffp-contract=fast therefore
    // cannot fuse them into an FMA, matching the AST interpreter and the VM.
    void scale(const Instruction& ins) {
        const Index src = arg(ins, 0);
        if (slot_type(src) != Type::F64) {
            invalid("Scale operand must be f64");
        }
        if (ins.dst == none || slot_type(ins.dst) != Type::F64) {
            invalid("Scale destination must be f64");
        }
        if (!std::isfinite(ins.number) || !std::isfinite(ins.offset)) {
            invalid("Scale conversion constants must be finite");
        }
        std::string result = load(src);
        if (ins.number != 1.0) {
            const std::string product = temp();
            line(product + " = fmul double " + result + ", " + double_bits(ins.number));
            result = product;
        }
        if (ins.offset != 0.0) {
            if (ins.number != 1.0) {
                const std::string rounded = temp();
                line("store volatile double " + result + ", ptr " + slot_name(ins.dst));
                line(rounded + " = load volatile double, ptr " + slot_name(ins.dst));
                result = rounded;
            }
            const std::string sum = temp();
            line(sum + " = fadd double " + result + ", " + double_bits(ins.offset));
            result = sum;
        }
        require_finite(result, ins.pos, "numeric overflow: the unit conversion result is not a finite f64");
        store(ins.dst, Type::F64, result);
    }

    void compare(const Instruction& ins, Type type, const std::string& a, const std::string& b) {
        const std::string_view op = ins.text;
        const bool equality = op == "==" || op == "!=";
        const std::string result = temp();
        switch (type.kind) {
        case Type::I32: {
            const std::string pred = op == "==" ? "eq" : op == "!=" ? "ne" : op == "<" ? "slt"
                                   : op == "<=" ? "sle" : op == ">" ? "sgt" : "sge";
            line(result + " = icmp " + pred + " i32 " + a + ", " + b);
            break;
        }
        case Type::F64: {
            const std::string pred = op == "==" ? "oeq" : op == "!=" ? "une" : op == "<" ? "olt"
                                   : op == "<=" ? "ole" : op == ">" ? "ogt" : "oge";
            line(result + " = fcmp " + pred + " double " + a + ", " + b);
            break;
        }
        case Type::Bool:
            if (!equality) {
                invalid("ordered comparison of booleans");
            }
            line(result + " = icmp " + (op == "==" ? "eq" : "ne") + " i1 " + a + ", " + b);
            break;
        case Type::Text: {
            if (!equality) {
                invalid("ordered comparison of text");
            }
            const auto [a_data, a_size] = text_parts(a);
            const auto [b_data, b_size] = text_parts(b);
            ctx_.runtime.text_equal = true;
            const std::string equal = temp();
            line(equal + " = call i32 @salus_text_equal(ptr " + a_data + ", i64 " + a_size + ", ptr " + b_data +
                 ", i64 " + b_size + ")");
            line(result + " = icmp " + (op == "==" ? "ne" : "eq") + " i32 " + equal + ", 0");
            break;
        }
        case Type::Phi:
        case Type::PatientId:
        case Type::Array:
        case Type::Struct:
        case Type::Range:
            invalid("comparison of protected or aggregate values");
        case Type::Channel:
        case Type::TaskScope:
        case Type::Atomic:
            invalid("comparison of task handles");
        case Type::PointLps:
        case Type::PointRas:
        case Type::AffineLpsRas:
        case Type::AffineRasLps:
            invalid("comparison of spatial values");
        case Type::Unit:
            invalid("comparison of unit values");
        }
        store(ins.dst, Type::Bool, result);
    }

    std::string array_at(const std::string& handle, const std::string& index) {
        ctx_.runtime.array_at = true;
        const std::string cell = temp();
        line(cell + " = call ptr @salus_array_at(ptr " + handle + ", i32 " + index + ")");
        return cell;
    }

    // Inline {first, exclusive stop, inclusive spelling}. Only the private
    // iterator copy advances. All i32 endpoints and their successors fit i64.
    void range(const Instruction& ins) {
        const auto cursor = arg(ins, 0);
        if (ins.op == Op::MakeRange) {
            const auto first = temp(), end = temp(), past = temp();
            line(first + " = sext i32 " + load(cursor) + " to i64");
            line(end + " = sext i32 " + load(arg(ins, 1)) + " to i64");
            line(past + " = add i64 " + end + ", " + std::to_string(ins.integer));
            const auto a = temp(), b = temp(), value = temp();
            line(a + " = insertvalue [3 x i64] poison, i64 " + first + ", 0");
            line(b + " = insertvalue [3 x i64] " + a + ", i64 " + past + ", 1");
            line(value + " = insertvalue [3 x i64] " + b + ", i64 " + std::to_string(ins.integer) + ", 2");
            store(ins.dst, Type::Range, value);
            return;
        }
        const auto value = load(cursor), first = temp();
        line(first + " = extractvalue [3 x i64] " + value + ", 0");
        if (ins.op == Op::RangeHasNext) {
            const auto past = temp(), more = temp();
            line(past + " = extractvalue [3 x i64] " + value + ", 1");
            line(more + " = icmp slt i64 " + first + ", " + past);
            store(ins.dst, Type::Bool, more);
        } else {
            const auto item = temp(), next = temp(), updated = temp();
            line(item + " = trunc i64 " + first + " to i32");
            line(next + " = add i64 " + first + ", 1");
            line(updated + " = insertvalue [3 x i64] " + value + ", i64 " + next + ", 0");
            store(cursor, Type::Range, updated);
            store(ins.dst, Type::I32, item);
        }
    }

    std::string owned_cell(const std::string& object, const std::string& index) {
        ctx_.runtime.owned_cell = true;
        const std::string cell = temp();
        line(cell + " = call ptr @salus_owned_cell(ptr " + object + ", i32 " + index + ")");
        return cell;
    }

    std::string owned_new(std::int32_t count, const std::string& destructor, const std::string& drop_hit,
                          Position pos) {
        ctx_.runtime.owned_new = true;
        const std::string object = temp();
        line(object + " = call ptr @salus_owned_new(i32 " + std::to_string(count) + ", ptr " + destructor +
             ", ptr " + drop_hit + ", " + position_args(pos) + ")");
        return object;
    }

    // Stores one child of a freshly allocated aggregate. Move-only children
    // are transferred out of their source slot; copy arrays are retained.
    void store_child(const std::string& object, std::int32_t index, Type type, Index src) {
        if (slot_type(src) != type) invalid("aggregate member type mismatch");
        const std::string value = load(src);
        const std::string cell = owned_cell(object, std::to_string(index));
        if (is_counted(type)) {
            retain(value, type); // The cell owns its own reference.
        }
        line("store " + llvm_type(type) + ' ' + value + ", ptr " + cell);
        using salus::native::OwnedChild;
        const auto tag = [&](OwnedChild kind) {
            ctx_.runtime.owned_tag = true;
            line("call void @salus_owned_tag(ptr " + object + ", i32 " + std::to_string(index) + ", i32 " +
                 std::to_string(static_cast<std::int32_t>(kind)) + ")");
        };
        if (owns_type(type)) {
            tag(OwnedChild::Owned);
            clear(src);
        } else if (is_copy_array(type)) {
            tag(OwnedChild::SharedArray);
        } else if (is_counted_text(type)) {
            tag(OwnedChild::SharedText);
        }
    }

    void make_array(const Instruction& ins) {
        if (ins.dst == none) {
            invalid("array constructor without destination slot");
        }
        const Type type = slot_type(ins.dst);
        const ArrayShape& shape = shape_of(ctx_.module, type);
        const std::int32_t operands = ins.op == Op::RepeatArray ? 1 : shape.length;
        if (ins.args.size() != static_cast<std::size_t>(operands)) {
            invalid("array initializer count does not match its shape");
        }
        const std::int32_t count = shape.length == 0 ? 0 : operands;
        if (owns_type(type)) {
            if (ins.op == Op::RepeatArray && shape.length > 1) {
                invalid("repeat of a move-only value");
            }
            const std::string object = owned_new(count, "null", "null", ins.pos);
            for (std::int32_t i = 0; i < count; ++i) {
                store_child(object, i, shape.element, ins.args[i]);
            }
            place_owned(ins.dst, type, object);
            return;
        }
        ctx_.runtime.array_new = true;
        const std::string handle = temp();
        using salus::native::ArrayElement;
        const auto element = is_array(shape.element) ? ArrayElement::NestedArray :
                             is_counted_text(shape.element) ? ArrayElement::SharedText : ArrayElement::Scalar;
        line(handle + " = call ptr @salus_array_new(i32 " + std::to_string(count) + ", i32 " +
             std::to_string(static_cast<std::int32_t>(element)) + ")");
        for (std::int32_t i = 0; i < count; ++i) {
            const Index src = arg(ins, i);
            if (slot_type(src) != shape.element) {
                invalid("array element type mismatch");
            }
            const std::string value = load(src);
            if (is_counted(shape.element)) retain(value, shape.element); // One owned reference per physical cell.
            const std::string cell = array_at(handle, std::to_string(i));
            line("store " + llvm_type(shape.element) + ' ' + value + ", ptr " + cell);
        }
        assign(ins.dst, type, handle, true);
    }

    void index_array(const Instruction& ins) {
        if (ins.args.size() != 2) {
            invalid("array index takes exactly two operands");
        }
        const Index array = arg(ins, 0);
        const Index index = arg(ins, 1);
        const Type array_type = slot_type(array);
        const ArrayShape& shape = shape_of(ctx_.module, array_type);
        if (slot_type(index) != Type::I32) {
            invalid("array index must be i32");
        }
        if (ins.dst != none && slot_type(ins.dst) != shape.element) {
            invalid("array index result type mismatch");
        }
        const std::string handle = load(array);
        const std::string position = load(index);
        const std::string in_bounds = temp();
        line(in_bounds + " = icmp ult i32 " + position + ", " + std::to_string(shape.length));
        check(in_bounds, ins.pos, "panic.index", "array index out of bounds");
        if (ins.dst == none) {
            return;
        }
        if (owns_type(array_type)) {
            const std::string cell = owned_cell(handle, position);
            const std::string value = temp();
            line(value + " = load " + llvm_type(shape.element) + ", ptr " + cell);
            if (ins.op == Op::TakeElement) {
                line("store ptr null, ptr " + cell);
                place_owned(ins.dst, shape.element, value);
            } else {
                store(ins.dst, shape.element, value); // Borrowed until the receiver is released.
            }
            return;
        }
        if (ins.op == Op::TakeElement) invalid("taking an element requires a move-only array");
        const std::string cell = array_at(handle, position);
        const std::string value = temp();
        line(value + " = load " + llvm_type(shape.element) + ", ptr " + cell);
        assign(ins.dst, shape.element, value, false);
    }

    void make_struct(const Instruction& ins) {
        if (ins.dst == none) {
            invalid("struct constructor without destination slot");
        }
        const Type type = slot_type(ins.dst);
        const StructShape& shape = structure_of(ctx_.module, type);
        const auto& fields = shape.layout(ins.integer);
        if (ins.args.size() != fields.size()) {
            invalid("struct initializer count does not match its shape");
        }
        std::string destructor = "null";
        std::string drop_hit = "null";
        if (shape.destructor != none) {
            if (shape.destructor >= ctx_.module.functions.size()) {
                invalid("destructor index out of range");
            }
            destructor = destructor_symbol(shape.destructor);
            if (ctx_.hits) {
                drop_hit = std::string(kDropHit);
            }
        }
        const std::string object =
            owned_new(static_cast<std::int32_t>(fields.size()), destructor, drop_hit, ins.pos);
        for (std::size_t i = 0; i < fields.size(); ++i) {
            store_child(object, static_cast<std::int32_t>(i), fields[i], ins.args[i]);
        }
        place_owned(ins.dst, type, object);
    }

    // Field borrows move-only children and copies copyable ones; TakeField
    // moves the child out and clears its cell.
    void field(const Instruction& ins) {
        const Index src = arg(ins, 0);
        const auto& shape = structure_of(ctx_.module, slot_type(src));
        const Type type = shape.layout(ins.integer).at(ins.target);
        const std::string cell = owned_cell(load(src), std::to_string(ins.target));
        const std::string value = temp();
        line(value + " = load " + llvm_type(type) + ", ptr " + cell);
        if (ins.op == Op::TakeField) {
            if (!owns_type(type)) invalid("taking a field requires a move-only type");
            line("store ptr null, ptr " + cell);
            place_owned(ins.dst, type, value);
        } else {
            assign(ins.dst, type, value, false); // Borrow a move-only field or retain a shared copy array.
        }
    }

    // Drops owning slots in operand order, clearing each before destruction.
    void drop(const Instruction& ins) {
        for (Index slot : ins.args) {
            if (!owns_type(slot_type(slot))) invalid("drop requires a move-only slot");
            const std::string value = load(slot);
            clear(slot);
            drop_owned(value);
        }
    }

    // ---- Cooperative tasks: channels, scopes and spawns -------------------

    void task_call(const Instruction& ins, const char* callee, Type result,
                   std::initializer_list<Type> parameters) {
        if (!ctx_.module.tasks || ins.args.size() != parameters.size()) invalid("invalid task operation");
        std::string args;
        Index index = 0;
        for (Type type : parameters) {
            const Index slot = arg(ins, index++);
            if (slot_type(slot) != type) invalid("task argument type mismatch");
            args += llvm_type(type) + ' ' + load(slot) + ", ";
        }
        args += position_args(ins.pos);
        if (result == Type::Bool) {
            // C ABI flags are i32; the MIR result is an i1 (or discarded).
            const std::string flag = throwing_call("i32", callee, args);
            if (ins.dst == none) return;
            const std::string value = temp();
            line(value + " = icmp ne i32 " + flag + ", 0");
            store(ins.dst, Type::Bool, value);
            return;
        }
        if (result == Type::Unit && ins.dst != none) invalid("unit task operation with destination slot");
        store(ins.dst, result, throwing_call(llvm_type(result), callee, args));
    }

    // JumpExpired(scope) / JumpCancelled(): nonthrowing polls branching to
    // the target when nonzero, otherwise falling through (no branch hits).
    void poll_jump(const Instruction& ins) {
        if (!ctx_.module.tasks) invalid("task operation in a module without tasks");
        if (ins.dst != none) invalid("conditional jump has no result");
        if (ins.target >= fn_.code.size()) invalid("control-flow target out of range");
        const std::string flag = temp();
        if (ins.op == Op::JumpExpired) {
            if (ins.args.size() != 1) invalid("invalid task operation");
            const Index scope = arg(ins, 0);
            if (slot_type(scope) != Type::TaskScope) invalid("task argument type mismatch");
            const std::string handle = load(scope);
            ctx_.runtime.scope_expired = true;
            line(flag + " = call i32 @salus_scope_expired(i32 " + handle + ")");
        } else {
            if (!ins.args.empty()) invalid("invalid task operation");
            ctx_.runtime.task_cancelled = true;
            line(flag + " = call i32 @salus_task_cancelled()");
        }
        const std::string taken = temp();
        line(taken + " = icmp ne i32 " + flag + ", 0");
        const std::string next = fresh_label();
        line("br i1 " + taken + ", label %" + pc_label(ins.target) + ", label %" + next);
        start_block(next);
    }

    // Propagates cancellation: the MIR already emitted the normal drops, so
    // only the frame's copy-array references are released before returning a
    // zero value, bypassing the return hit, postconditions and %retval.
    void cancel_return(const Instruction& ins) {
        if (!ctx_.module.tasks) invalid("task operation in a module without tasks");
        if (ins.dst != none || !ins.args.empty()) invalid("cancel return takes no operands");
        release_counted_slots();
        if (fn_.result == Type::Unit) {
            line("ret void");
        } else {
            line("ret " + llvm_type(fn_.result) + " zeroinitializer");
        }
        open_ = false;
    }

    // Packs the evaluated arguments into a runtime-owned box and submits the
    // target's callback. Copy arrays are stored and retained by the runtime.
    void spawn(const Instruction& ins) {
        if (!ctx_.module.tasks) invalid("task operation in a module without tasks");
        if (ins.dst != none) invalid("spawn has no result");
        if (ins.target >= ctx_.module.functions.size()) invalid("spawn target out of range");
        const Function& callee = ctx_.module.functions[ins.target];
        const bool job = ins.op == Op::SpawnJob;
        if (callee.result != (job ? Type::I32 : Type::Unit)) invalid("spawn target result type mismatch");
        if (ins.args.size() != 1 + callee.parameters + job ||
            callee.parameters > callee.slots.size()) {
            invalid("spawn argument count mismatch");
        }
        const Index scope = arg(ins, 0);
        if (slot_type(scope) != Type::TaskScope) invalid("expected a spawn scope");
        for (std::size_t k = 0; k < callee.parameters; ++k) {
            const Type type = callee.slots[k];
            if (slot_type(arg(ins, k + 1)) != type) invalid("spawn argument type mismatch");
            if (owns_type(type)) invalid("move-only spawn parameter");
        }
        const std::string scope_value = load(scope);
        ctx_.runtime.args_new = true;
        const std::string box = throwing_call("ptr", "@salus_args_new", "i32 " + std::to_string(callee.parameters));
        for (std::size_t k = 0; k < callee.parameters; ++k) {
            const Type type = callee.slots[k];
            const std::string value = load(ins.args[k + 1]);
            const std::string index = std::to_string(k);
            if (is_copy_array(type)) {
                ctx_.runtime.args_keep_array = true;
                line("call void @salus_args_keep_array(ptr " + box + ", i32 " + index + ", ptr " + value + ")");
            } else if (is_counted_text(type)) {
                ctx_.runtime.args_keep_text = true;
                line("call void @salus_args_keep_text(ptr " + box + ", i32 " + index + ", ptr " + value + ")");
            } else {
                ctx_.runtime.args_cell = true;
                const std::string cell = temp();
                line(cell + " = call ptr @salus_args_cell(ptr " + box + ", i32 " + index + ")");
                line("store " + llvm_type(type) + ' ' + value + ", ptr " + cell);
            }
        }
        const char* symbol = "@salus_task_spawn";
        std::string operands = "i32 " + scope_value + ", ptr " + task_symbol(ins.target) + ", ptr " + box +
                               ", " + position_args(ins.pos);
        if (job) {
            if (slot_type(ins.args.back()) != Type::I32) invalid("expected a job priority");
            operands += ", i32 " + load(ins.args.back());
            if (ctx_.ahead_kernels[ins.target]) {
                ctx_.runtime.job_spawn_ahead = true;
                symbol = "@salus_job_spawn_ahead";
            } else {
                ctx_.runtime.job_spawn = true;
                symbol = "@salus_job_spawn";
            }
        } else {
            ctx_.runtime.task_spawn = true;
        }
        throwing_call("void", symbol, operands);
    }

    void call(const Instruction& ins) {
        if (ins.target >= ctx_.module.functions.size()) {
            invalid("call target out of range");
        }
        const Function& callee = ctx_.module.functions[ins.target];
        if (ins.args.size() != callee.parameters || callee.parameters > callee.slots.size()) {
            invalid("call argument count mismatch");
        }
        std::vector<std::string> values;
        for (std::size_t k = 0; k < ins.args.size(); ++k) {
            const Index src = arg(ins, k);
            if (slot_type(src) != callee.slots[k]) {
                invalid("call argument type mismatch");
            }
            values.push_back(llvm_type(callee.slots[k]) + ' ' + load(src));
        }
        hit("mir.call", ins.pos);
        if (ctx_.owning) {
            ctx_.runtime.check_call = true;
            throwing_call("void", "@salus_check_call",
                          "i32 %depth, ptr " + ctx_.pool.c_string(callee.name) + ", ptr " +
                              ctx_.pool.c_string(ctx_.source) + ", " + position_args(ins.pos));
            // Transfer move-only arguments owned by the callee.
            for (std::size_t k = 0; k < ins.args.size(); ++k) {
                if (owns_type(callee.slots[k])) {
                    clear(ins.args[k]);
                }
            }
        } else {
            const std::string within = temp();
            line(within + " = icmp slt i32 %depth, " + std::to_string(call_limit));
            check(within, ins.pos, "",
                  "recursion limit of " + std::to_string(call_limit) + " nested calls exceeded in `" +
                      callee.name + "`");
        }
        const std::string depth = temp();
        line(depth + " = add nuw nsw i32 %depth, 1");
        std::string list = "i32 " + depth;
        for (const std::string& value : values) {
            list += ", " + value;
        }
        if (callee.result == Type::Unit && ins.dst != none) {
            invalid("unit call with destination slot");
        }
        const std::string result = throwing_call(llvm_type(callee.result), function_symbol(ins.target), list);
        if (callee.result == Type::Unit) return;
        if (owns_type(callee.result)) place_owned(ins.dst, callee.result, result);
        else assign(ins.dst, callee.result, result, true);
    }

    void print(const Instruction& ins) {
        const Index src = arg(ins, 0);
        const Type type = slot_type(src);
        if (!ins.text.empty() && type != Type::F64) {
            invalid("unit suffix on non-f64 print");
        }
        switch (type.kind) {
        case Type::I32: {
            const std::string value = load(src);
            ctx_.runtime.write_i32 = true;
            line("call void @salus_write_i32(i32 " + value + ")");
            return;
        }
        case Type::Range:
            ctx_.runtime.write_range = true;
            line("call void @salus_write_range(ptr " + slot_name(src) + ")");
            return;
        case Type::F64: {
            const std::string value = load(src);
            if (ins.text.empty()) {
                ctx_.runtime.write_f64 = true;
                line("call void @salus_write_f64(double " + value + ")");
            } else {
                ctx_.runtime.write_quantity = true;
                const std::string unit = ctx_.pool.bytes(ins.text);
                line("call void @salus_write_quantity(double " + value + ", ptr " + unit + ", i64 " +
                     std::to_string(ins.text.size()) + ")");
            }
            return;
        }
        case Type::Bool: {
            const std::string value = load(src);
            ctx_.runtime.write_bool = true;
            const std::string wide = temp();
            line(wide + " = zext i1 " + value + " to i32");
            line("call void @salus_write_bool(i32 " + wide + ")");
            return;
        }
        case Type::Text: {
            const std::string value = load(src);
            ctx_.runtime.write_text = true;
            const auto [data, size] = text_parts(value);
            line("call void @salus_write_text(ptr " + data + ", i64 " + size + ")");
            return;
        }
        case Type::Phi:
        case Type::PatientId:
            invalid("print of protected value");
        case Type::Array:
            invalid("print of array value");
        case Type::Struct:
            invalid("print of struct value");
        case Type::Channel:
        case Type::TaskScope:
        case Type::Atomic:
            invalid("print of task handle");
        case Type::PointLps:
        case Type::PointRas: {
            const std::string value = load(src);
            const auto [x, y, z] = point_parts(value);
            const std::string label = spatial_label(type);
            ctx_.runtime.write_point = true;
            line("call void @salus_write_point(double " + x + ", double " + y + ", double " + z + ", ptr " +
                 ctx_.pool.bytes(label) + ", i64 " + std::to_string(label.size()) + ")");
            return;
        }
        case Type::AffineLpsRas:
        case Type::AffineRasLps: {
            const std::string label = spatial_label(type);
            ctx_.runtime.write_text = true;
            line("call void @salus_write_text(ptr " + ctx_.pool.bytes(label) + ", i64 " +
                 std::to_string(label.size()) + ")");
            return;
        }
        case Type::Unit:
            break;
        }
        invalid("print of unit value");
    }

    // Checked f-string: every operand is validated against its static
    // display kind before any code is emitted, then a fresh builder receives
    // one append per operand (the address of the checked frame slot plus its
    // label). No user code runs between the appends. The builder is parked in
    // %fmt so an unwinding append releases it; the finished text owns one
    // reference and is transferred into the destination.
    void format(const Instruction& ins) {
        using salus::native::FormatKind;
        if (ins.format_units.size() != ins.args.size()) invalid("format unit count does not match its operands");
        if (ins.dst != none && slot_type(ins.dst) != Type::Text) invalid("format result must be text");
        const std::string parked(kFormatSlot);
        ctx_.runtime.format_new = true;
        const std::string builder = throwing_call("ptr", "@salus_format_new", "");
        line("store ptr " + builder + ", ptr " + parked);
        for (std::size_t i = 0; i < ins.args.size(); ++i) {
            const Index slot = arg(ins, i);
            const Type type = slot_type(slot);
            std::string label = ins.format_units[i];
            if (!label.empty() && type != Type::F64) invalid("format unit on a non-f64 operand");
            FormatKind kind;
            switch (type.kind) {
            case Type::Text: kind = FormatKind::Text; break;
            case Type::I32: kind = FormatKind::I32; break;
            case Type::Range: kind = FormatKind::Range; break;
            case Type::F64: kind = FormatKind::F64; break;
            case Type::Bool: kind = FormatKind::Bool; break;
            case Type::PointLps: case Type::PointRas:
                kind = FormatKind::Point;
                label = spatial_label(type);
                break;
            case Type::AffineLpsRas: case Type::AffineRasLps:
                kind = FormatKind::Affine;
                label = spatial_label(type);
                break;
            default: invalid("format operand cannot be displayed");
            }
            const std::string bytes = label.empty() ? "null" : ctx_.pool.bytes(label);
            ctx_.runtime.format_append = true;
            throwing_call("void", "@salus_format_append",
                          "ptr " + builder + ", i32 " + std::to_string(static_cast<std::int32_t>(kind)) +
                          ", ptr " + slot_name(slot) + ", ptr " + bytes + ", i64 " + std::to_string(label.size()));
        }
        line("store ptr null, ptr " + parked); // Ownership leaves the builder slot.
        assign(ins.dst, Type::Text, builder, true);
    }

    // Text operands are borrowed through the call. Text results carry one new reference.
    void text_call(const Instruction& ins, const char* callee, bool& used, Type result,
                   std::initializer_list<Type> parameters) {
        if (ins.args.size() != parameters.size()) invalid("text operation arity mismatch");
        used = true;
        std::string args;
        Index index = 0;
        for (Type parameter : parameters) {
            const Index slot = arg(ins, index++);
            if (slot_type(slot) != parameter) invalid("text operand type mismatch");
            if (!args.empty()) args += ", ";
            args += llvm_type(parameter) + ' ' + load(slot);
        }
        if (result == Type::Text) {
            const std::string output = throwing_call("ptr", callee, args);
            if (ins.op == Op::ReadLine) {
                const std::string ok = temp();
                line(ok + " = icmp ne ptr " + output + ", null");
                check(ok, ins.pos, "", "cannot read a UTF-8 input line");
            }
            assign(ins.dst, result, output, true);
            return;
        }
        const std::string scalar = temp();
        line(scalar + " = call i32 " + callee + "(" + args + ")");
        if (result == Type::Bool) {
            const std::string flag = temp();
            line(flag + " = icmp ne i32 " + scalar + ", 0");
            store(ins.dst, result, flag);
        } else {
            store(ins.dst, result, scalar);
        }
    }

    // ---- Spatial values: inline [3 x double] points, i1 affine markers ----

    using PointParts = std::array<std::string, 3>;

    PointParts point_parts(const std::string& point) {
        PointParts parts;
        for (std::size_t axis = 0; axis < parts.size(); ++axis) {
            parts[axis] = temp();
            line(parts[axis] + " = extractvalue " + std::string(kPointType) + ' ' + point + ", " + std::to_string(axis));
        }
        return parts;
    }

    std::string make_point_value(const PointParts& parts) {
        std::string point = "poison";
        for (std::size_t axis = 0; axis < parts.size(); ++axis) {
            const std::string next = temp();
            line(next + " = insertvalue " + std::string(kPointType) + ' ' + point + ", double " +
                 parts[axis] + ", " + std::to_string(axis));
            point = next;
        }
        return point;
    }

    void make_point(const Instruction& ins) {
        if (ins.args.size() != 3) invalid("point constructor takes exactly three operands");
        PointParts values;
        for (std::size_t axis = 0; axis < values.size(); ++axis) {
            const Index coordinate = arg(ins, axis);
            if (slot_type(coordinate) != Type::F64) invalid("point coordinates must be f64");
            values[axis] = load(coordinate);
        }
        if (ins.dst == none) return;
        const Type type = slot_type(ins.dst);
        if (!is_point(type)) invalid("point constructor destination must be a point");
        store(ins.dst, type, make_point_value(values));
    }

    void affine_flip(const Instruction& ins) {
        if (!ins.args.empty()) invalid("affine constructor takes no operands");
        if (ins.dst == none) return;
        const Type type = slot_type(ins.dst);
        if (!is_affine(type)) invalid("affine constructor destination must be an affine");
        store(ins.dst, type, "false");
    }

    void apply_affine(const Instruction& ins) {
        if (ins.args.size() != 2) invalid("affine application takes exactly two operands");
        const Index transform = arg(ins, 0);
        const Index point = arg(ins, 1);
        const Type affine_type = slot_type(transform);
        const Type point_type = slot_type(point);
        Type from = Type::Unit;
        Type to = Type::Unit;
        if (affine_type == Type::AffineLpsRas) {
            from = Type::PointLps;
            to = Type::PointRas;
        } else if (affine_type == Type::AffineRasLps) {
            from = Type::PointRas;
            to = Type::PointLps;
        } else {
            invalid("affine application requires an affine operand");
        }
        if (point_type != from) invalid("affine application point frame mismatch");
        if (ins.dst != none && slot_type(ins.dst) != to) invalid("affine application result type mismatch");
        const std::string value = load(point);
        hit("mir.arithmetic", ins.pos);
        const auto [x, y, z] = point_parts(value);
        const std::string nx = temp();
        const std::string ny = temp();
        line(nx + " = fneg double " + x);
        line(ny + " = fneg double " + y);
        const std::string result = make_point_value({nx, ny, z});
        store(ins.dst, to, result);
    }

    void distance(const Instruction& ins) {
        if (ins.args.size() != 2) invalid("distance takes exactly two operands");
        const Index left = arg(ins, 0);
        const Index right = arg(ins, 1);
        const Type type = slot_type(left);
        if (!is_point(type)) invalid("distance requires point operands");
        if (slot_type(right) != type) invalid("distance operand frames differ");
        if (ins.dst != none && slot_type(ins.dst) != Type::F64) invalid("distance result must be f64");
        const std::string a = load(left);
        const std::string b = load(right);
        hit("mir.arithmetic", ins.pos);
        const auto from = point_parts(a);
        const auto to = point_parts(b);
        PointParts delta;
        for (std::size_t axis = 0; axis < delta.size(); ++axis) {
            delta[axis] = temp();
            line(delta[axis] + " = fsub double " + from[axis] + ", " + to[axis]);
        }
        ctx_.runtime.hypot3 = true;
        const std::string result = temp();
        line(result + " = call double @salus_hypot3(double " + delta[0] + ", double " + delta[1] +
             ", double " + delta[2] + ")");
        require_finite(result, ins.pos, "numeric overflow: the distance is not a finite f64");
        store(ins.dst, Type::F64, result);
    }

    void guard(const Instruction& ins) {
        const Index cond = arg(ins, 0);
        if (slot_type(cond) != Type::Bool) {
            invalid("guard condition must be bool");
        }
        std::string panic;
        std::string message;
        if (ins.text == "pre") {
            panic = "panic.pre";
            message = "precondition failed in `" + fn_.name + "`";
        } else if (ins.text == "post") {
            panic = "panic.post";
            message = "postcondition failed in `" + fn_.name + "`";
        } else if (ins.text == "assert") {
            panic = "panic.assert";
            message = "assertion failed";
        } else {
            invalid("unknown guard kind `" + ins.text + "`");
        }
        check(load(cond), ins.pos, panic, message);
    }

    void branch(const Instruction& ins) {
        const Index cond = arg(ins, 0);
        if (slot_type(cond) != Type::Bool) {
            invalid("branch condition must be bool");
        }
        const std::string value = load(cond);
        if (!ctx_.hits) {
            line("br i1 " + value + ", label %" + pc_label(ins.target) + ", label %" + pc_label(ins.otherwise));
            open_ = false;
            return;
        }
        const std::string taken = fresh_label();
        const std::string not_taken = fresh_label();
        line("br i1 " + value + ", label %" + taken + ", label %" + not_taken);
        start_block(taken);
        hit("mir.branch.true", ins.pos);
        line("br label %" + pc_label(ins.target));
        start_block(not_taken);
        hit("mir.branch.false", ins.pos);
        line("br label %" + pc_label(ins.otherwise));
        open_ = false;
    }

    void ret(const Instruction& ins) {
        if (ins.args.size() != (fn_.result == Type::Unit ? 0u : 1u)) {
            invalid("return operand count does not match the function result");
        }
        std::string value;
        if (fn_.result != Type::Unit) {
            const Index src = arg(ins, 0);
            if (slot_type(src) != fn_.result) invalid("return type mismatch");
            value = load(src);
            if (is_counted(fn_.result)) retain(value, fn_.result); // Transferred to the caller after frame cleanup.
            if (owns_type(fn_.result)) clear(src);       // Moved to the caller.
            if (has_counted_slots_) line("store " + llvm_type(fn_.result) + ' ' + value + ", ptr %retval");
        }
        hit("mir.return", ins.pos);
        if (has_counted_slots_) {
            exit_used_ = true;
            line("br label %exit");
        } else if (fn_.result == Type::Unit) {
            line("ret void");
        } else {
            line("ret " + llvm_type(fn_.result) + ' ' + value);
        }
        open_ = false;
    }

    // Releases every counted frame reference: copy arrays, dynamic text slots
    // and a pending format builder (null references are no-ops).
    void release_counted_slots() {
        for (Index s = 0; s < fn_.slots.size(); ++s) {
            if (is_counted(fn_.slots[s])) {
                const std::string handle = temp();
                line(handle + " = load ptr, ptr " + slot_name(s));
                release(handle, fn_.slots[s]);
            }
        }
        if (format_slot_) {
            const std::string builder = temp();
            line(builder + " = load ptr, ptr " + std::string(kFormatSlot));
            release(builder, Type::Text);
        }
    }

    // Shared normal-return path for frame-owned references.
    void emit_exit() {
        start_block("exit");
        release_counted_slots();
        if (fn_.result == Type::Unit) {
            line("ret void");
        } else {
            const std::string value = temp();
            line(value + " = load " + llvm_type(fn_.result) + ", ptr %retval");
            line("ret " + llvm_type(fn_.result) + ' ' + value);
        }
        open_ = false;
    }

    void unwind_drop(Index slot) {
        const std::string value = temp();
        line(value + " = load ptr, ptr " + slot_name(slot));
        clear(slot);
        ctx_.runtime.owned_drop = true;
        line("call void @salus_owned_drop(ptr " + value + ", i32 %depth)");
    }

    // Exceptional frame cleanup: live owners in reverse allocation order,
    // the protected result last, then every shared reference.
    void emit_landing_pad() {
        start_block("lpad");
        line("%lp = landingpad { ptr, i32 } cleanup");
        for (auto it = fn_.owners.rbegin(); it != fn_.owners.rend(); ++it) {
            if (*it != fn_.protected_result) {
                unwind_drop(*it);
            }
        }
        if (fn_.protected_result != none) {
            unwind_drop(fn_.protected_result);
        }
        release_counted_slots();
        line("resume { ptr, i32 } %lp");
        open_ = false;
    }
};

// Implicit destructor entry: recursion check against the declaration, then the
// lowered destructor body one frame deeper with a borrowed self.
void emit_destructor_callback(const Context& ctx, Index function, std::ostream& out) {
    const Function& dtor = ctx.module.functions.at(function);
    if (dtor.parameters != 1 || dtor.slots.empty() || dtor.slots[0].kind != Type::Struct) {
        invalid("destructor must take exactly one struct parameter");
    }
    if (dtor.result != Type::Unit) {
        invalid("destructor must return unit");
    }
    ctx.runtime.check_call = true;
    const std::string name = ctx.pool.c_string(dtor.name);
    const std::string source = ctx.pool.c_string(ctx.source);
    out << "define internal void " << destructor_symbol(function) << "(i32 %parent, ptr %self)" << ctx.attributes
        << " {\nentry:\n";
    out << "  call void @salus_check_call(i32 %parent, ptr " << name << ", ptr " << source << ", "
        << position_args(dtor.pos) << ")\n";
    out << "  %depth = add nuw nsw i32 %parent, 1\n";
    out << "  call void " << function_symbol(function) << "(i32 %depth, ptr %self)\n";
    out << "  ret void\n}\n\n";
}

void emit_drop_hit(const Context& ctx, std::ostream& out) {
    ctx.runtime.hit = true;
    const std::string normal = ctx.pool.c_string("mir.drop.normal");
    const std::string unwind = ctx.pool.c_string("mir.drop.unwind");
    out << "define internal void " << kDropHit << "(i32 %unwinding, i32 %line, i32 %col)" << ctx.attributes
        << " {\nentry:\n";
    out << "  %unwind = icmp ne i32 %unwinding, 0\n";
    out << "  %point = select i1 %unwind, ptr " << unwind << ", ptr " << normal << '\n';
    out << "  call void @salus_hit(ptr %point, i32 %line, i32 %col)\n";
    out << "  ret void\n}\n\n";
}

void emit_trace(const Function& entry, bool result, RuntimeUse& runtime, std::ostream& out) {
    if (!result) {
        return;
    }
    if (entry.result == Type::Unit) {
        runtime.result_unit = true;
        out << "  call void @salus_result_unit()\n";
        return;
    }
    if (entry.result != Type::I32) {
        invalid("entry result must be unit or i32 to be traced");
    }
    runtime.result_i32 = true;
    out << "  call void @salus_result_i32(i32 %result)\n";
}

void emit_main(const Context& ctx, bool result, std::ostream& out) {
    const Module& module = ctx.module;
    RuntimeUse& runtime = ctx.runtime;
    const Function& entry = module.functions[module.entry];
    // Exception-based modules (structures or dynamic text) catch Salus panics
    // in salus_try_main after the frames have unwound and released.
    const bool guarded = ctx.owning;
    if (guarded) out << "define internal i32 " << kEntryThunk;
    else out << "define i32 @main";
    out << "()" << ctx.attributes << " {\nentry:\n";
    const std::string invocation = "call " + llvm_type(entry.result) + ' ' + function_symbol(module.entry) + "(i32 1)";
    if (entry.result == Type::Unit) {
        out << "  " << invocation << '\n';
    } else {
        out << "  %result = " << invocation << '\n';
        if (module.owns(entry.result)) {
            runtime.owned_drop = true;
            out << "  call void @salus_owned_drop(ptr %result, i32 0)\n";
        } else if (is_array(entry.result)) {
            runtime.array_release = true;
            out << "  call void @salus_array_release(ptr %result)\n";
        } else if (ctx.dynamic_text && is_text_like(entry.result)) {
            runtime.text_release = true;
            out << "  call void @salus_text_release(ptr %result)\n";
        }
    }
    emit_trace(entry, result, runtime, out);
    out << "  ret i32 0\n}\n\n";
    if (!guarded) return;
    runtime.try_main = true;
    out << "define i32 @main()" << ctx.attributes << " {\nentry:\n";
    out << "  %status = call i32 @salus_try_main(ptr " << kEntryThunk << ")\n";
    out << "  ret i32 %status\n}\n";
}

// Task entry for one spawn target: unpacks the typed argument cells of the
// runtime-owned box and runs the lowered target as a fresh root frame. The
// callee prologue retains its copy-array parameters; the box keeps its own.
void emit_task_callback(const Context& ctx, Index function, std::ostream& out) {
    if (function >= ctx.module.functions.size()) invalid("spawn target out of range");
    const Function& target = ctx.module.functions[function];
    if (target.parameters > target.slots.size()) invalid("function has more parameters than slots");
    const std::string result_type = llvm_type(target.result);
    out << "define internal " << result_type << ' ' << task_symbol(function) << "(ptr %args)"
        << ctx.attributes << " {\nentry:\n";
    std::string list = "i32 1";
    for (Index p = 0; p < target.parameters; ++p) {
        const Type type = target.slots[p];
        if (type == Type::Unit) invalid("unit parameter");
        if (ctx.module.owns(type)) invalid("move-only spawn parameter");
        ctx.runtime.args_cell = true;
        const std::string index = std::to_string(p);
        out << "  %c" << index << " = call ptr @salus_args_cell(ptr %args, i32 " << index << ")\n";
        out << "  %v" << index << " = load " << llvm_type(type) << ", ptr %c" << index << '\n';
        list += ", " + llvm_type(type) + " %v" + index;
    }
    if (target.result == Type::I32) {
        out << "  %result = call i32 " << function_symbol(function) << '(' << list << ")\n  ret i32 %result\n";
    } else {
        out << "  call void " << function_symbol(function) << '(' << list << ")\n  ret void\n";
    }
    out << "}\n\n";
}

// Scheduler-driven native entry: a parameterless root thunk, an optional
// result hook run only after a successful schedule, and @main forwarding the
// process arguments and scheduling options to salus_tasks_main.
void emit_tasks_main(const Context& ctx, const RunOptions& options, std::ostream& out) {
    const Module& module = ctx.module;
    const Function& entry = module.functions[module.entry];
    RuntimeUse& runtime = ctx.runtime;

    std::string result_hook = "null";
    if (options.result_trace != nullptr) {
        if (entry.result == Type::Unit) {
            runtime.result_unit = true;
            result_hook = std::string(kResultUnitShim);
        } else if (entry.result == Type::I32) {
            runtime.result_i32 = true;
            result_hook = "@salus_result_i32";
        } else {
            invalid("entry result must be unit or i32 to be traced");
        }
    }

    out << "define internal i32 " << kEntryThunk << "()" << ctx.attributes << " {\nentry:\n";
    const std::string invocation = "call " + llvm_type(entry.result) + ' ' + function_symbol(module.entry) + "(i32 1)";
    if (entry.result == Type::Unit) {
        out << "  " << invocation << '\n';
        out << "  ret i32 0\n";
    } else if (entry.result == Type::I32) {
        out << "  %result = " << invocation << '\n';
        out << "  ret i32 %result\n";
    } else {
        invalid("a task entry must return unit or i32");
    }
    out << "}\n\n";

    if (options.result_trace != nullptr && entry.result == Type::Unit) {
        out << "define internal void " << kResultUnitShim << "(i32 %ignored)" << ctx.attributes << " {\nentry:\n";
        out << "  call void @salus_result_unit()\n";
        out << "  ret void\n}\n\n";
    }

    std::string hit_hook = "null";
    if (ctx.hits) {
        runtime.hit = true;
        hit_hook = "@salus_hit";
    }
    const int order = options.child_first ? 1 : options.newest_first ? 2 : 0;
    const int trace = options.task_trace != nullptr ? 1 : 0;
    std::string wrapper = "@salus_tasks_main";
    std::string path_arg;
    if (options.choices) {
        path_arg = ", ptr " + ctx.pool.c_string(coop::format_schedule_path(options.choices->prefix()));
        if (options.fingerprint) {
            wrapper += "_pinned";
            path_arg += ", ptr " + ctx.pool.c_string(options.fingerprint->encode());
            runtime.tasks_main_pinned = true;
        } else {
            wrapper += "_path";
            runtime.tasks_main_path = true;
        }
    } else {
        runtime.tasks_main = true;
    }
    out << "define i32 @main(i32 %argc, ptr %argv)" << ctx.attributes << " {\nentry:\n";
    out << "  %status = call i32 " << wrapper << "(i32 %argc, ptr %argv, ptr " << kEntryThunk << ", ptr "
        << ctx.pool.c_string(ctx.source) << ", " << position_args(entry.pos) << ", i32 " << order << ", i32 "
        << trace << ", ptr " << hit_hook << ", ptr " << result_hook << path_arg << ")\n";
    out << "  ret i32 %status\n}\n";
}

} // namespace

void emit_llvm(const Module& module, const std::string& source, std::ostream& ir, bool hits,
               const RunOptions& options, bool sanitize_native) {
    if (module.entry >= module.functions.size()) {
        invalid("module has no entry function");
    }
    if (module.functions[module.entry].parameters != 0) {
        invalid("entry function must not take parameters");
    }

    ConstantPool pool;
    RuntimeUse runtime;
    bool dynamic_text = false;
    std::set<Index> spawn_targets;
    std::vector<Index> job_targets;
    for (const Function& function : module.functions) {
        for (const Instruction& ins : function.code) {
            if (ins.op == Op::Spawn || ins.op == Op::SpawnJob) spawn_targets.insert(ins.target);
            if (ins.op == Op::SpawnJob) job_targets.push_back(ins.target);
            // Every producer of owned dynamic text enables counted text slots.
            if (ins.op == Op::Format || ins.op == Op::ReadLine || ins.op == Op::TextField) dynamic_text = true;
        }
    }
    const bool owning = !module.structures.empty() || module.tasks || dynamic_text;
    const auto ahead = ahead_kernels(module, std::move(job_targets));
    const Context context{module, source, hits, owning, dynamic_text, pool, runtime, ahead,
                          sanitize_native ? " sanitize_address" : ""};

    std::ostringstream body;
    for (Index index = 0; index < module.functions.size(); ++index) {
        FunctionEmitter(context, index, body).emit();
    }
    bool has_destructor = false;
    for (const StructShape& shape : module.structures) {
        if (shape.destructor == none) continue;
        emit_destructor_callback(context, shape.destructor, body);
        has_destructor = true;
    }
    if (hits && has_destructor) emit_drop_hit(context, body);
    for (Index target : spawn_targets) {
        emit_task_callback(context, target, body);
    }
    if (module.tasks) {
        emit_tasks_main(context, options, body);
    } else {
        emit_main(context, options.result_trace != nullptr, body);
    }

    ir << "; Salus MIR module\n\n";
    pool.emit(ir);
    runtime.emit(ir);
    ir << body.str();
}

} // namespace salus::mir
