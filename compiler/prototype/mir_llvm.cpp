// Textual LLVM IR (opaque pointers, LLVM 16+) generator for the Salus MIR.
//
// Every MIR slot becomes an entry-block alloca; every MIR instruction that is
// a jump target (or follows a terminator) starts a basic block named `pcN`.
// Runtime checks branch to small failure blocks that report through the C ABI
// runtime (salus_fail is noreturn). Observation hooks (hits and results) are
// emitted, and declared, only when requested.

#include "mir.hpp"

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace salus::mir {

namespace {

constexpr std::string_view kTextType = "{ ptr, i64 }";
constexpr std::string_view kHexDigits = "0123456789ABCDEF";

[[noreturn]] void invalid(const std::string& what) {
    throw std::logic_error("emit_llvm: " + what);
}

std::string llvm_type(Type type) {
    switch (type) {
    case Type::Unit: return "void";
    case Type::I32: return "i32";
    case Type::F64: return "double";
    case Type::Bool: return "i1";
    case Type::Text: return std::string(kTextType);
    }
    invalid("unknown type");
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

std::string slot_name(Index slot) {
    return "%s" + std::to_string(slot);
}

std::string pc_label(Index pc) {
    return "pc" + std::to_string(pc);
}

bool is_arithmetic(std::string_view op) {
    return op == "+" || op == "-" || op == "*" || op == "/";
}

// Private immutable byte arrays, deduplicated and numbered in first-use order.
class ConstantPool {
public:
    std::string bytes(const std::string& data) {
        const auto [it, inserted] = ids_.try_emplace(data, entries_.size());
        if (inserted) {
            entries_.push_back(data);
        }
        return "@.str." + std::to_string(it->second);
    }

    std::string c_string(std::string_view data) {
        std::string terminated(data);
        terminated.push_back('\0');
        return bytes(terminated);
    }

    void emit(std::ostream& out) const {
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
    std::map<std::string, std::size_t> ids_;
    std::vector<std::string> entries_;
};

// Which external functions the generated code actually references.
struct RuntimeUse {
    bool write_i32 = false;
    bool write_f64 = false;
    bool write_bool = false;
    bool write_text = false;
    bool audit = false;
    bool text_equal = false;
    bool fail = false;
    bool hit = false;
    bool result_unit = false;
    bool result_i32 = false;
    bool fabs = false;

    void emit(std::ostream& out) const {
        const std::pair<bool, std::string_view> declarations[] = {
            {write_i32, "declare void @salus_write_i32(i32)"},
            {write_f64, "declare void @salus_write_f64(double)"},
            {write_bool, "declare void @salus_write_bool(i32)"},
            {write_text, "declare void @salus_write_text(ptr, i64)"},
            {audit, "declare void @salus_audit(ptr, i64)"},
            {text_equal, "declare i32 @salus_text_equal(ptr, i64, ptr, i64)"},
            {fail, "declare void @salus_fail(ptr, i32, i32, ptr) noreturn"},
            {hit, "declare void @salus_hit(ptr, i32, i32)"},
            {result_unit, "declare void @salus_result_unit()"},
            {result_i32, "declare void @salus_result_i32(i32)"},
            {fabs, "declare double @llvm.fabs.f64(double)"},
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
    ConstantPool& pool;
    RuntimeUse& runtime;
};

class FunctionEmitter {
public:
    FunctionEmitter(const Context& context, Index index, std::ostream& out)
        : ctx_(context), fn_(context.module.functions[index]), index_(index), out_(out) {}

    void emit() {
        if (fn_.parameters > fn_.slots.size()) {
            invalid("function has more parameters than slots");
        }
        out_ << "define internal " << llvm_type(fn_.result) << ' ' << function_symbol(index_)
             << "(i32 %depth";
        for (Index p = 0; p < fn_.parameters; ++p) {
            if (fn_.slots[p] == Type::Unit) {
                invalid("unit parameter");
            }
            out_ << ", " << llvm_type(fn_.slots[p]) << " %p" << p;
        }
        out_ << ") {\nentry:\n";
        for (Index s = 0; s < fn_.slots.size(); ++s) {
            if (fn_.slots[s] != Type::Unit) {
                line(slot_name(s) + " = alloca " + llvm_type(fn_.slots[s]));
            }
        }
        for (Index p = 0; p < fn_.parameters; ++p) {
            line("store " + llvm_type(fn_.slots[p]) + " %p" + std::to_string(p) + ", ptr " + slot_name(p));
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
            instruction(fn_.code[pc]);
        }
        if (open_) {
            line("unreachable");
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
    std::vector<bool> leader_;

    void line(const std::string& text) { out_ << "  " << text << '\n'; }

    std::string temp() { return "%t" + std::to_string(next_temp_++); }

    std::string fresh_label() { return "b" + std::to_string(next_label_++); }

    void start_block(const std::string& label) {
        out_ << label << ":\n";
        open_ = true;
    }

    void find_leaders() {
        leader_.assign(fn_.code.size(), false);
        if (!leader_.empty()) {
            leader_[0] = true;
        }
        const auto mark = [this](Index target) {
            if (target >= fn_.code.size()) {
                invalid("control-flow target out of range");
            }
            leader_[target] = true;
        };
        for (const Instruction& ins : fn_.code) {
            if (ins.op == Op::Branch) {
                mark(ins.target);
                mark(ins.otherwise);
            } else if (ins.op == Op::Jump) {
                mark(ins.target);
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

    std::pair<std::string, std::string> text_parts(const std::string& text) {
        const std::string data = temp();
        const std::string size = temp();
        line(data + " = extractvalue " + std::string(kTextType) + ' ' + text + ", 0");
        line(size + " = extractvalue " + std::string(kTextType) + ' ' + text + ", 1");
        return {data, size};
    }

    static std::string position_args(Position pos) {
        return "i32 " + std::to_string(pos.line) + ", i32 " + std::to_string(pos.column);
    }

    void hit(std::string_view point, Position pos) {
        if (!ctx_.hits) {
            return;
        }
        ctx_.runtime.hit = true;
        line("call void @salus_hit(ptr " + ctx_.pool.c_string(point) + ", " + position_args(pos) + ")");
    }

    void fail(Position pos, std::string_view message) {
        ctx_.runtime.fail = true;
        const std::string source = ctx_.pool.c_string(ctx_.source);
        const std::string text = ctx_.pool.c_string(message);
        line("call void @salus_fail(ptr " + source + ", " + position_args(pos) + ", ptr " + text + ")");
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
        case Op::String: {
            const std::string data = ctx_.pool.bytes(ins.text);
            store(ins.dst, Type::Text,
                  "{ ptr " + data + ", i64 " + std::to_string(ins.text.size()) + " }");
            return;
        }
        case Op::Copy:
        case Op::Bind: {
            const Index src = arg(ins, 0);
            const std::string value = load(src);
            if (ins.op == Op::Bind) {
                hit("mir.bind", ins.pos);
            }
            store(ins.dst, slot_type(src), value);
            return;
        }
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
        }
        invalid("unknown instruction");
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
        ctx_.runtime.fabs = true;
        const std::string magnitude = temp();
        const std::string finite = temp();
        line(magnitude + " = call double @llvm.fabs.f64(double " + result + ")");
        line(finite + " = fcmp olt double " + magnitude + ", " +
             double_bits(std::numeric_limits<double>::infinity()));
        check(finite, ins.pos, "", "numeric overflow: the result of `" + ins.text + "` is not a finite f64");
        store(ins.dst, Type::F64, result);
    }

    void compare(const Instruction& ins, Type type, const std::string& a, const std::string& b) {
        const std::string_view op = ins.text;
        const bool equality = op == "==" || op == "!=";
        const std::string result = temp();
        switch (type) {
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
        case Type::Unit:
            invalid("comparison of unit values");
        }
        store(ins.dst, Type::Bool, result);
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
        const std::string within = temp();
        line(within + " = icmp slt i32 %depth, " + std::to_string(call_limit));
        check(within, ins.pos, "",
              "recursion limit of " + std::to_string(call_limit) + " nested calls exceeded in `" + callee.name + "`");
        const std::string depth = temp();
        line(depth + " = add nuw nsw i32 %depth, 1");
        std::string list = "i32 " + depth;
        for (const std::string& value : values) {
            list += ", " + value;
        }
        const std::string invocation = "call " + llvm_type(callee.result) + ' ' + function_symbol(ins.target) +
                                       '(' + list + ')';
        if (callee.result == Type::Unit) {
            if (ins.dst != none) {
                invalid("unit call with destination slot");
            }
            line(invocation);
        } else {
            const std::string result = temp();
            line(result + " = " + invocation);
            store(ins.dst, callee.result, result);
        }
    }

    void print(const Instruction& ins) {
        const Index src = arg(ins, 0);
        const Type type = slot_type(src);
        const std::string value = load(src);
        switch (type) {
        case Type::I32:
            ctx_.runtime.write_i32 = true;
            line("call void @salus_write_i32(i32 " + value + ")");
            return;
        case Type::F64:
            ctx_.runtime.write_f64 = true;
            line("call void @salus_write_f64(double " + value + ")");
            return;
        case Type::Bool: {
            ctx_.runtime.write_bool = true;
            const std::string wide = temp();
            line(wide + " = zext i1 " + value + " to i32");
            line("call void @salus_write_bool(i32 " + wide + ")");
            return;
        }
        case Type::Text: {
            ctx_.runtime.write_text = true;
            const auto [data, size] = text_parts(value);
            line("call void @salus_write_text(ptr " + data + ", i64 " + size + ")");
            return;
        }
        case Type::Unit:
            break;
        }
        invalid("print of unit value");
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
        if (ins.args.size() > 1) {
            invalid("return with more than one operand");
        }
        if (ins.args.empty()) {
            if (fn_.result != Type::Unit) {
                invalid("missing return value");
            }
            hit("mir.return", ins.pos);
            line("ret void");
        } else {
            const Index src = arg(ins, 0);
            if (slot_type(src) != fn_.result) {
                invalid("return type mismatch");
            }
            const std::string value = load(src);
            hit("mir.return", ins.pos);
            line("ret " + llvm_type(fn_.result) + ' ' + value);
        }
        open_ = false;
    }
};

void emit_main(const Module& module, bool result, RuntimeUse& runtime, std::ostream& out) {
    const Function& entry = module.functions[module.entry];
    out << "define i32 @main() {\nentry:\n";
    const std::string invocation = "call " + llvm_type(entry.result) + ' ' + function_symbol(module.entry) + "(i32 1)";
    if (entry.result == Type::Unit) {
        out << "  " << invocation << '\n';
        if (result) {
            runtime.result_unit = true;
            out << "  call void @salus_result_unit()\n";
        }
    } else {
        out << "  %result = " << invocation << '\n';
        if (result) {
            if (entry.result != Type::I32) {
                invalid("entry result must be unit or i32 to be traced");
            }
            runtime.result_i32 = true;
            out << "  call void @salus_result_i32(i32 %result)\n";
        }
    }
    out << "  ret i32 0\n}\n";
}

} // namespace

void emit_llvm(const Module& module, const std::string& source, std::ostream& ir, bool hits, bool result) {
    if (module.entry >= module.functions.size()) {
        invalid("module has no entry function");
    }
    if (module.functions[module.entry].parameters != 0) {
        invalid("entry function must not take parameters");
    }

    ConstantPool pool;
    RuntimeUse runtime;
    const Context context{module, source, hits, pool, runtime};

    std::ostringstream body;
    for (Index index = 0; index < module.functions.size(); ++index) {
        FunctionEmitter(context, index, body).emit();
    }
    emit_main(module, result, runtime, body);

    ir << "; Salus MIR module\n\n";
    pool.emit(ir);
    runtime.emit(ir);
    ir << body.str();
}

} // namespace salus::mir
