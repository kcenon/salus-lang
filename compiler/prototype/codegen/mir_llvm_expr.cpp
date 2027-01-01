#include "mir_llvm_internal.hpp"
#include "mir_verify.hpp"
#include "live_io.hpp"
#include "duration.hpp"
#include "float_bounds.hpp"
#include "i32.hpp"
#include "schedule_path.hpp"
#include "replay_fingerprint.hpp"
#include "units.hpp"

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

namespace salus::mir::llvm_codegen {

using namespace llvm_detail;

void FunctionEmitter::copy(const Instruction& ins) {
    const Index src = arg(ins, 0);
    const Type type = slot_type(src);
    if (ins.op == Op::Bind) {
        hit("mir.bind", ins.pos);
    }
    if (ctx_.unboxed.is_unboxed(type)) {
        if (ins.dst == none) {
            if (ctx_.unboxed.type_needs_drop(type) && !is_unboxed_borrowed_slot(src)) {
                emit_drop_unboxed_at(unboxed_ptr(src), type, false);
            }
            return;
        }
        if (ins.dst == src) return;
        if (is_unboxed_borrowed_slot(ins.dst)) {
            store_borrowed_ptr(ins.dst, unboxed_ptr(src));
        } else {
            const std::string sp = unboxed_ptr(src);
            emit_unboxed_copy(slot_name(ins.dst), sp, type);
            if (ctx_.unboxed.type_needs_drop(type)) emit_clear_unboxed_at(sp, type);
        }
        return;
    }
    const std::string value = load(src);
    if (!owns_type(type)) {
        assign(ins.dst, type, value, false);
        return;
    }
    if (ins.dst != none && !owner_slot_[ins.dst]) {
        store(ins.dst, type, value);
        return;
    }
    if (ins.dst == none && !owner_slot_[src]) {
        return;
    }
    if (ins.dst == src) {
        return;
    }
    clear(src);
    place_owned(ins.dst, type, value);
}

void FunctionEmitter::unary(const Instruction& ins) {
    const Index src = arg(ins, 0);
    const Type type = slot_type(src);
    const std::string value = load(src);
    if (ins.text == "+" && (is_signed_integer(type) || type == Type::F64 || type == Type::F32)) {
        store(ins.dst, type, value);
    } else if (ins.text == "-" && type == Type::I8) {
        const std::string ok = temp();
        line(ok + " = icmp ne i8 " + value + ", -128");
        check(ok, ins.pos, "panic.integer-overflow", "i8 overflow in `-`");
        const std::string result = temp();
        line(result + " = sub i8 0, " + value);
        store(ins.dst, type, result);
    } else if (ins.text == "-" && type == Type::I16) {
        const std::string ok = temp();
        line(ok + " = icmp ne i16 " + value + ", -32768");
        check(ok, ins.pos, "panic.integer-overflow", "i16 overflow in `-`");
        const std::string result = temp();
        line(result + " = sub i16 0, " + value);
        store(ins.dst, type, result);
    } else if (ins.text == "-" && type == Type::I32) {
        const std::string ok = temp();
        line(ok + " = icmp ne i32 " + value + ", -2147483648");
        check(ok, ins.pos, "panic.integer-overflow", "i32 overflow in `-`");
        const std::string result = temp();
        line(result + " = sub i32 0, " + value);
        store(ins.dst, type, result);
    } else if (ins.text == "-" && type == Type::I64) {
        const std::string ok = temp();
        line(ok + " = icmp ne i64 " + value + ", -9223372036854775808");
        check(ok, ins.pos, "panic.integer-overflow", "i64 overflow in `-`");
        const std::string result = temp();
        line(result + " = sub i64 0, " + value);
        store(ins.dst, type, result);
    } else if (ins.text == "-" && (type == Type::F64 || type == Type::F32)) {
        const std::string result = temp();
        line(result + " = fneg " + llvm_type(type) + " " + value);
        store(ins.dst, type, result);
    } else if (ins.text == "!" && type == Type::Bool) {
        const std::string result = temp();
        line(result + " = xor i1 " + value + ", true");
        store(ins.dst, type, result);
    } else if (ins.text == "~" && (is_signed_integer(type) || is_unsigned_integer(type))) {
        const std::string result = temp();
        line(result + " = xor " + llvm_type(type) + " " + value + ", -1");
        store(ins.dst, type, result);
    } else {
        invalid("unsupported unary operator `" + ins.text + "`");
    }
}

void FunctionEmitter::binary(const Instruction& ins) {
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
        if (type == Type::I8) {
            i8_arithmetic(ins, a, b);
        } else if (type == Type::I16) {
            i16_arithmetic(ins, a, b);
        } else if (type == Type::I32) {
            i32_arithmetic(ins, a, b);
        } else if (type == Type::I64) {
            i64_arithmetic(ins, a, b);
        } else if (type == Type::U32) {
            u32_arithmetic(ins, a, b);
        } else if (type == Type::U64) {
            u64_arithmetic(ins, a, b);
        } else if (type == Type::USize) {
            usize_arithmetic(ins, a, b);
        } else if (type == Type::F64 || type == Type::F32) {
            float_arithmetic(ins, type, a, b);
        } else {
            invalid("arithmetic on non-numeric operands");
        }
    } else if (is_bitwise_op(ins.text)) {
        bitwise_op(ins, type, a, b);
    } else if (is_comparison(ins.text)) {
        compare(ins, type, a, b);
    } else {
        invalid("unsupported binary operator `" + ins.text + "`");
    }
}

std::string FunctionEmitter::checked_i32(const std::string& wide, Position pos, std::string_view overflow) {
    const std::string result = temp();
    const std::string back = temp();
    const std::string ok = temp();
    line(result + " = trunc i64 " + wide + " to i32");
    line(back + " = sext i32 " + result + " to i64");
    line(ok + " = icmp eq i64 " + back + ", " + wide);
    check(ok, pos, "panic.integer-overflow", overflow);
    return result;
}

void FunctionEmitter::i8_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
    const std::string overflow = "i8 overflow in `" + ins.text + "`";
    std::string result;
    if (ins.text == "/" || ins.text == "%") {
        const std::string nonzero = temp();
        line(nonzero + " = icmp ne i8 " + b + ", 0");
        check(nonzero, ins.pos, "panic.integer-div-zero", "i8 division by zero");
        const std::string is_min = temp();
        const std::string is_neg_one = temp();
        const std::string both = temp();
        const std::string ok = temp();
        line(is_min + " = icmp eq i8 " + a + ", -128");
        line(is_neg_one + " = icmp eq i8 " + b + ", -1");
        line(both + " = and i1 " + is_min + ", " + is_neg_one);
        line(ok + " = xor i1 " + both + ", true");
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = temp();
        line(result + (ins.text == "/" ? " = sdiv i8 " : " = srem i8 ") + a + ", " + b);
    } else {
        const std::string opcode = ins.text == "+" ? "add" : ins.text == "-" ? "sub" : "mul";
        const std::string wide_a = temp();
        const std::string wide_b = temp();
        const std::string wide = temp();
        const std::string narrow = temp();
        const std::string back = temp();
        const std::string ok = temp();
        line(wide_a + " = sext i8 " + a + " to i32");
        line(wide_b + " = sext i8 " + b + " to i32");
        line(wide + " = " + opcode + " nsw i32 " + wide_a + ", " + wide_b);
        line(narrow + " = trunc i32 " + wide + " to i8");
        line(back + " = sext i8 " + narrow + " to i32");
        line(ok + " = icmp eq i32 " + back + ", " + wide);
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = narrow;
    }
    store(ins.dst, Type::I8, result);
}

void FunctionEmitter::i16_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
    const std::string overflow = "i16 overflow in `" + ins.text + "`";
    std::string result;
    if (ins.text == "/" || ins.text == "%") {
        const std::string nonzero = temp();
        line(nonzero + " = icmp ne i16 " + b + ", 0");
        check(nonzero, ins.pos, "panic.integer-div-zero", "i16 division by zero");
        const std::string is_min = temp();
        const std::string is_neg_one = temp();
        const std::string both = temp();
        const std::string ok = temp();
        line(is_min + " = icmp eq i16 " + a + ", -32768");
        line(is_neg_one + " = icmp eq i16 " + b + ", -1");
        line(both + " = and i1 " + is_min + ", " + is_neg_one);
        line(ok + " = xor i1 " + both + ", true");
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = temp();
        line(result + (ins.text == "/" ? " = sdiv i16 " : " = srem i16 ") + a + ", " + b);
    } else {
        const std::string opcode = ins.text == "+" ? "add" : ins.text == "-" ? "sub" : "mul";
        const std::string wide_a = temp();
        const std::string wide_b = temp();
        const std::string wide = temp();
        const std::string narrow = temp();
        const std::string back = temp();
        const std::string ok = temp();
        line(wide_a + " = sext i16 " + a + " to i32");
        line(wide_b + " = sext i16 " + b + " to i32");
        line(wide + " = " + opcode + " nsw i32 " + wide_a + ", " + wide_b);
        line(narrow + " = trunc i32 " + wide + " to i16");
        line(back + " = sext i16 " + narrow + " to i32");
        line(ok + " = icmp eq i32 " + back + ", " + wide);
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = narrow;
    }
    store(ins.dst, Type::I16, result);
}

void FunctionEmitter::i32_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
    const std::string overflow = "i32 overflow in `" + ins.text + "`";
    std::string result;
    if (ins.text == "/" || ins.text == "%") {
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
        line(result + (ins.text == "/" ? " = sdiv i32 " : " = srem i32 ") + a + ", " + b);
    } else {
        const std::string opcode = ins.text == "+" ? "add" : ins.text == "-" ? "sub" : "mul";
        const std::string wide_a = temp();
        const std::string wide_b = temp();
        const std::string wide = temp();
        line(wide_a + " = sext i32 " + a + " to i64");
        line(wide_b + " = sext i32 " + b + " to i64");
        line(wide + " = " + opcode + " nsw i64 " + wide_a + ", " + wide_b);
        result = checked_i32(wide, ins.pos, overflow);
    }
    store(ins.dst, Type::I32, result);
}

void FunctionEmitter::i64_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
    const std::string overflow = "i64 overflow in `" + ins.text + "`";
    std::string result;
    if (ins.text == "/" || ins.text == "%") {
        const std::string nonzero = temp();
        line(nonzero + " = icmp ne i64 " + b + ", 0");
        check(nonzero, ins.pos, "panic.integer-div-zero", "i64 division by zero");
        const std::string is_min = temp();
        const std::string is_neg_one = temp();
        const std::string both = temp();
        const std::string ok = temp();
        line(is_min + " = icmp eq i64 " + a + ", -9223372036854775808");
        line(is_neg_one + " = icmp eq i64 " + b + ", -1");
        line(both + " = and i1 " + is_min + ", " + is_neg_one);
        line(ok + " = xor i1 " + both + ", true");
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = temp();
        line(result + (ins.text == "/" ? " = sdiv i64 " : " = srem i64 ") + a + ", " + b);
    } else {
        const std::string opcode = ins.text == "+" ? "add" : ins.text == "-" ? "sub" : "mul";
        const std::string wide_a = temp();
        const std::string wide_b = temp();
        const std::string wide = temp();
        const std::string narrow = temp();
        const std::string back = temp();
        const std::string ok = temp();
        line(wide_a + " = sext i64 " + a + " to i128");
        line(wide_b + " = sext i64 " + b + " to i128");
        line(wide + " = " + opcode + " nsw i128 " + wide_a + ", " + wide_b);
        line(narrow + " = trunc i128 " + wide + " to i64");
        line(back + " = sext i64 " + narrow + " to i128");
        line(ok + " = icmp eq i128 " + back + ", " + wide);
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = narrow;
    }
    store(ins.dst, Type::I64, result);
}

void FunctionEmitter::u32_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
    const std::string overflow = "u32 overflow in `" + ins.text + "`";
    std::string result;
    if (ins.text == "/" || ins.text == "%") {
        const std::string nonzero = temp();
        line(nonzero + " = icmp ne i32 " + b + ", 0");
        check(nonzero, ins.pos, "panic.integer-div-zero", "u32 division by zero");
        result = temp();
        line(result + (ins.text == "/" ? " = udiv i32 " : " = urem i32 ") + a + ", " + b);
    } else if (ins.text == "-") {
        const std::string ok = temp();
        line(ok + " = icmp uge i32 " + a + ", " + b);
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = temp();
        line(result + " = sub i32 " + a + ", " + b);
    } else {
        const std::string opcode = ins.text == "+" ? "add" : "mul";
        const std::string wide_a = temp();
        const std::string wide_b = temp();
        const std::string wide = temp();
        const std::string ok = temp();
        line(wide_a + " = zext i32 " + a + " to i64");
        line(wide_b + " = zext i32 " + b + " to i64");
        line(wide + " = " + opcode + " nuw i64 " + wide_a + ", " + wide_b);
        line(ok + " = icmp ule i64 " + wide + ", 4294967295");
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = temp();
        line(result + " = trunc i64 " + wide + " to i32");
    }
    store(ins.dst, Type::U32, result);
}

void FunctionEmitter::u64_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
    const std::string overflow = "u64 overflow in `" + ins.text + "`";
    std::string result;
    if (ins.text == "/" || ins.text == "%") {
        const std::string nonzero = temp();
        line(nonzero + " = icmp ne i64 " + b + ", 0");
        check(nonzero, ins.pos, "panic.integer-div-zero", "u64 division by zero");
        result = temp();
        line(result + (ins.text == "/" ? " = udiv i64 " : " = urem i64 ") + a + ", " + b);
    } else if (ins.text == "-") {
        const std::string ok = temp();
        line(ok + " = icmp uge i64 " + a + ", " + b);
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = temp();
        line(result + " = sub i64 " + a + ", " + b);
    } else {
        const std::string opcode = ins.text == "+" ? "add" : "mul";
        const std::string wide_a = temp();
        const std::string wide_b = temp();
        const std::string wide = temp();
        const std::string ok = temp();
        line(wide_a + " = zext i64 " + a + " to i128");
        line(wide_b + " = zext i64 " + b + " to i128");
        line(wide + " = " + opcode + " nuw i128 " + wide_a + ", " + wide_b);
        line(ok + " = icmp ule i128 " + wide + ", 18446744073709551615");
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = temp();
        line(result + " = trunc i128 " + wide + " to i64");
    }
    store(ins.dst, Type::U64, result);
}

void FunctionEmitter::usize_arithmetic(const Instruction& ins, const std::string& a, const std::string& b) {
    const std::string overflow = "usize overflow in `" + ins.text + "`";
    std::string result;
    if (ins.text == "/" || ins.text == "%") {
        const std::string nonzero = temp();
        line(nonzero + " = icmp ne i64 " + b + ", 0");
        check(nonzero, ins.pos, "panic.integer-div-zero", "usize division by zero");
        result = temp();
        line(result + (ins.text == "/" ? " = udiv i64 " : " = urem i64 ") + a + ", " + b);
    } else if (ins.text == "-") {
        const std::string ok = temp();
        line(ok + " = icmp uge i64 " + a + ", " + b);
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = temp();
        line(result + " = sub i64 " + a + ", " + b);
    } else {
        const std::string opcode = ins.text == "+" ? "add" : "mul";
        const std::string wide_a = temp();
        const std::string wide_b = temp();
        const std::string wide = temp();
        const std::string ok = temp();
        line(wide_a + " = zext i64 " + a + " to i128");
        line(wide_b + " = zext i64 " + b + " to i128");
        line(wide + " = " + opcode + " nuw i128 " + wide_a + ", " + wide_b);
        line(ok + " = icmp ule i128 " + wide + ", 18446744073709551615");
        check(ok, ins.pos, "panic.integer-overflow", overflow);
        result = temp();
        line(result + " = trunc i128 " + wide + " to i64");
    }
    store(ins.dst, Type::USize, result);
}

void FunctionEmitter::bitwise_op(const Instruction& ins, Type type, const std::string& a, const std::string& b) {
    if (!is_signed_integer(type) && !is_unsigned_integer(type)) {
        invalid("bitwise operator on unsupported operand type");
    }
    const std::string ty = llvm_type(type);
    std::string result;
    if (ins.text == "&" || ins.text == "|" || ins.text == "^") {
        const std::string opcode = ins.text == "&" ? "and" : ins.text == "|" ? "or" : "xor";
        result = temp();
        line(result + " = " + opcode + " " + ty + " " + a + ", " + b);
    } else {
        const std::string limit = (type == Type::I64 || type == Type::U64 || type == Type::USize) ? "64"
                                : (type == Type::I8 || type == Type::U8) ? "8"
                                : (type == Type::I16 || type == Type::U16) ? "16" : "32";
        const std::string msg = type == Type::I8  ? "i8 shift count out of range [0, 7]"
                              : type == Type::I16 ? "i16 shift count out of range [0, 15]"
                              : type == Type::I32 ? "i32 shift count out of range [0, 31]"
                              : type == Type::I64 ? "i64 shift count out of range [0, 63]"
                              : type == Type::U8  ? "u8 shift count out of range [0, 7]"
                              : type == Type::U16 ? "u16 shift count out of range [0, 15]"
                              : type == Type::U32 ? "u32 shift count out of range [0, 31]"
                              : type == Type::USize ? "usize shift count out of range [0, 63]"
                                                    : "u64 shift count out of range [0, 63]";
        const std::string ok = temp();
        line(ok + " = icmp ult " + ty + " " + b + ", " + limit);
        check(ok, ins.pos, "panic.integer-overflow", msg);
        const std::string opcode = ins.text == "<<" ? "shl" : (is_unsigned_integer(type) ? "lshr" : "ashr");
        result = temp();
        line(result + " = " + opcode + " " + ty + " " + a + ", " + b);
    }
    store(ins.dst, type, result);
}

void FunctionEmitter::float_bound(const Instruction& ins) {
    const bool minimum = ins.op == Op::FloatMin;
    if (minimum) ctx_.runtime.minimum = true;
    else ctx_.runtime.maximum = true;
    const auto a = load(arg(ins, 0));
    const auto b = load(arg(ins, 1));
    const auto selected = temp();
    const auto unordered = temp();
    const auto result = temp();
    // minimum/maximum은 부호 있는 0을 구분한다. NaN의 출력 표현은 세 실행기에서 통일한다.
    line(selected + " = call double @llvm." + (minimum ? "minimum" : "maximum") +
         ".f64(double " + a + ", double " + b + ")");
    line(unordered + " = fcmp uno double " + a + ", " + b);
    line(result + " = select i1 " + unordered + ", double " + double_bits(quiet_nan) + ", double " + selected);
    store(ins.dst, Type::F64, result);
}

void FunctionEmitter::float_arithmetic(const Instruction& ins, Type type, const std::string& a, const std::string& b) {
    const auto floating = llvm_type(type);
    std::string opcode;
    if (ins.text == "%") invalid("`%` requires i32 operands"); // 검사기가 실수 나머지를 거부한다.
    if (ins.text == "/") {
        if (ins.integer == 1) {
            const std::string result = temp();
            line(result + " = fdiv " + floating + " " + a + ", " + b);
            store(ins.dst, type, result);
            return;
        }
        const std::string nonzero = temp();
        line(nonzero + " = fcmp une " + floating + " " + b + ", " +
             (type == Type::F32 ? float32_bits(0.0f) : double_bits(0.0)));
        check(nonzero, ins.pos, "", "division by zero");
        opcode = "fdiv";
    } else {
        opcode = ins.text == "+" ? "fadd" : ins.text == "-" ? "fsub" : "fmul";
    }
    const std::string result = temp();
    line(result + " = " + opcode + " " + floating + " " + a + ", " + b);
    const auto message = "numeric overflow: the result of `" + ins.text + "` is not a finite ";
    if (type == Type::F32) require_finite32(result, ins.pos, message + "f32");
    else require_finite(result, ins.pos, message + "f64");
    store(ins.dst, type, result);
}

void FunctionEmitter::scale(const Instruction& ins) {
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
    if (!ctx_.skip_identity_finite_check || ins.number != 1.0 || ins.offset != 0.0)
        require_finite(result, ins.pos, "numeric overflow: the unit conversion result is not a finite f64");
    store(ins.dst, Type::F64, result);
}

void FunctionEmitter::compare(const Instruction& ins, Type type, const std::string& a, const std::string& b) {
    const std::string_view op = ins.text;
    const bool equality = op == "==" || op == "!=";
    const std::string result = temp();
    switch (type.kind) {
    case Type::I8: case Type::I16: case Type::I32: case Type::I64:
    case Type::U8: case Type::U16: case Type::U32: case Type::U64:
    case Type::USize: case Type::Char: {
        std::string pred = op == "==" ? "eq" : op == "!=" ? "ne" : op == "<" ? "slt"
                         : op == "<=" ? "sle" : op == ">" ? "sgt" : "sge";
        if ((is_unsigned_integer(type) || type == Type::Char) && !equality) pred.front() = 'u';
        line(result + " = icmp " + pred + ' ' + llvm_type(type) + ' ' + a + ", " + b);
        break;
    }
    case Type::RawPtr: {
        const std::string pred = op == "==" ? "eq" : op == "!=" ? "ne" : op == "<" ? "ult"
                               : op == "<=" ? "ule" : op == ">" ? "ugt" : "uge";
        line(result + " = icmp " + pred + " ptr " + a + ", " + b);
        break;
    }
    case Type::FnPtr: {
        if (!equality) {
            invalid("ordered comparison of function pointers");
        }
        line(result + " = icmp " + (op == "==" ? "eq" : "ne") + " ptr " + a + ", " + b);
        break;
    }
    case Type::F64: case Type::F32: {
        const std::string pred = op == "==" ? "oeq" : op == "!=" ? "une" : op == "<" ? "olt"
                               : op == "<=" ? "ole" : op == ">" ? "ogt" : "oge";
        line(result + " = fcmp " + pred + " " + llvm_type(type) + " " + a + ", " + b);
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
    case Type::Slice:
    case Type::Struct:
    case Type::Range:
    case Type::CellRef:
    case Type::Ref:
        invalid("comparison of protected or aggregate values");
    case Type::Channel:
    case Type::TaskScope:
    case Type::Atomic:
        invalid("comparison of task handles");
    case Type::PointLps:
    case Type::PointRas:
    case Type::PointSpace:
    case Type::AffineLpsRas:
    case Type::AffineRasLps:
        invalid("comparison of spatial values");
    case Type::Unit:
        invalid("comparison of unit values");
    }
    store(ins.dst, Type::Bool, result);
}

std::string FunctionEmitter::array_at(const std::string& handle, const std::string& index) {
    ctx_.runtime.array_at = true;
    const std::string cell = temp();
    line(cell + " = call ptr @salus_array_at(ptr " + handle + ", i32 " + index + ")");
    return cell;
}

void FunctionEmitter::range(const Instruction& ins) {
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

std::string FunctionEmitter::owned_cell(const std::string& object, const std::string& index) {
    ctx_.runtime.owned_cell = true;
    const std::string cell = temp();
    line(cell + " = call ptr @salus_owned_cell(ptr " + object + ", i32 " + index + ")");
    return cell;
}

std::string FunctionEmitter::owned_new(std::int32_t count, const std::string& destructor, const std::string& drop_hit,
                      Position pos, Index destructor_index) {
    forbid_class_c_alloc(pos, "boxed object");
    ctx_.runtime.owned_new = true;
    if (ctx_.repl) {
        const auto* fn = destructor_index == none ? nullptr : &ctx_.module.functions.at(destructor_index);
        const auto name = fn ? ctx_.pool.c_string(fn->name) : "null";
        return throwing_call("ptr", "@salus_repl_owned_new", "i32 " + std::to_string(count) +
            ", i32 " + std::to_string(fn ? fn->pos.file : 0) + ", ptr " + name + ", " + position_args(pos));
    }
    const std::string args = "i32 " + std::to_string(count) + ", ptr " + destructor +
        ", ptr " + drop_hit + ", " + position_args(pos);
    const std::string object = temp();
    line(object + " = call ptr @salus_owned_new(" + args + ")");
    return object;
}

void FunctionEmitter::store_child(const std::string& object, std::int32_t index, Type type, Index src) {
    if (slot_type(src) != type) invalid("aggregate member type mismatch");
    const std::string value = load_value(src);
    const std::string cell = owned_cell(object, std::to_string(index));
    if (is_counted(type)) {
        retain(value, type); // 셀은 자신의 참조를 소유한다.
    }
    line("store " + val_llvm_type(type) + ' ' + value + ", ptr " + cell);
    using salus::native::OwnedChild;
    const auto tag = [&](OwnedChild kind) {
        ctx_.runtime.owned_tag = true;
        line("call void @salus_owned_tag(ptr " + object + ", i32 " + std::to_string(index) + ", i32 " +
             std::to_string(static_cast<std::int32_t>(kind)) + ")");
    };
    if (owns_type(type) && !ctx_.unboxed.is_unboxed(type)) {
        tag(OwnedChild::Owned);
        clear(src);
    } else if (is_boxed_copy_array(type)) {
        tag(OwnedChild::SharedArray);
    } else if (is_counted_text(type)) {
        tag(OwnedChild::SharedText);
    }
}

void FunctionEmitter::make_array(const Instruction& ins) {
    if (ins.dst == none) {
        invalid("array constructor without destination slot");
    }
    const Type type = slot_type(ins.dst);
    const ArrayShape& shape = shape_of(ctx_.module, type);
    const std::int32_t operands = ins.op == Op::RepeatArray ? 1 : shape.length;
    if (ins.args.size() != static_cast<std::size_t>(operands)) {
        invalid("array initializer count does not match its shape");
    }
    if (owns_type(type) && ins.op == Op::RepeatArray && shape.length > 1) {
        invalid("repeat of a move-only value");
    }
    const std::int32_t count = shape.length == 0 ? 0 : operands;
    if (ctx_.unboxed.is_unboxed_array(type)) {
        const std::string dst_ptr = slot_name(ins.dst);
        const std::string& arr_ty = ctx_.unboxed.arrays[type.shape].llvm_type;
        const bool elem_unboxed = ctx_.unboxed.is_unboxed(shape.element);
        const bool elem_drop = ctx_.unboxed.type_needs_drop(shape.element);
        if (elem_unboxed) {
            if (ins.op == Op::RepeatArray) {
                if (count > 0) {
                    const Index src = arg(ins, 0);
                    if (slot_type(src) != shape.element) invalid("array element type mismatch");
                    const std::string sp = unboxed_ptr(src);
                    if (shape.length > 16) {
                        const std::string init_lbl = fresh_label();
                        const std::string head_lbl = fresh_label();
                        const std::string body_lbl = fresh_label();
                        const std::string done_lbl = fresh_label();
                        const std::string idx = temp(), cond = temp(), ep = temp(), next = temp();
                        line("br label %" + init_lbl);
                        start_block(init_lbl);
                        line("br label %" + head_lbl);
                        start_block(head_lbl);
                        line(idx + " = phi i32 [ 0, %" + init_lbl + " ], [ " + next + ", %" + body_lbl + " ]");
                        line(cond + " = icmp slt i32 " + idx + ", " + std::to_string(shape.length));
                        line("br i1 " + cond + ", label %" + body_lbl + ", label %" + done_lbl);
                        start_block(body_lbl);
                        line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " + idx);
                        emit_unboxed_copy(ep, sp, shape.element);
                        line(next + " = add nuw nsw i32 " + idx + ", 1");
                        line("br label %" + head_lbl);
                        start_block(done_lbl);
                    } else {
                        for (std::int32_t i = 0; i < shape.length; ++i) {
                            const std::string ep = temp();
                            line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " +
                                 std::to_string(i));
                            emit_unboxed_copy(ep, sp, shape.element);
                        }
                    }
                    if (elem_drop) emit_clear_unboxed_at(sp, shape.element);
                }
            } else {
                for (std::int32_t i = 0; i < count; ++i) {
                    const Index src = arg(ins, i);
                    if (slot_type(src) != shape.element) invalid("array element type mismatch");
                    const std::string sp = unboxed_ptr(src);
                    const std::string ep = temp();
                    line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " +
                         std::to_string(i));
                    emit_unboxed_copy(ep, sp, shape.element);
                    if (elem_drop) emit_clear_unboxed_at(sp, shape.element);
                }
            }
            return;
        }
        std::vector<std::string> vals;
        vals.reserve(static_cast<std::size_t>(count));
        for (std::int32_t i = 0; i < count; ++i) {
            const Index src = arg(ins, i);
            if (slot_type(src) != shape.element) invalid("array element type mismatch");
            vals.push_back(load_value(src));
        }
        const std::string elem_ty = val_llvm_type(shape.element);
        if (ins.op == Op::RepeatArray) {
            if (shape.length > 16) {
                const std::string init_lbl = fresh_label();
                const std::string head_lbl = fresh_label();
                const std::string body_lbl = fresh_label();
                const std::string done_lbl = fresh_label();
                const std::string idx = temp(), cond = temp(), ep = temp(), next = temp();
                line("br label %" + init_lbl);
                start_block(init_lbl);
                line("br label %" + head_lbl);
                start_block(head_lbl);
                line(idx + " = phi i32 [ 0, %" + init_lbl + " ], [ " + next + ", %" + body_lbl + " ]");
                line(cond + " = icmp slt i32 " + idx + ", " + std::to_string(shape.length));
                line("br i1 " + cond + ", label %" + body_lbl + ", label %" + done_lbl);
                start_block(body_lbl);
                line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " + idx);
                line("store " + elem_ty + ' ' + vals[0] + ", ptr " + ep);
                line(next + " = add nuw nsw i32 " + idx + ", 1");
                line("br label %" + head_lbl);
                start_block(done_lbl);
            } else {
                for (std::int32_t i = 0; i < shape.length; ++i) {
                    const std::string ep = temp();
                    line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " +
                         std::to_string(i));
                    line("store " + elem_ty + ' ' + vals[0] + ", ptr " + ep);
                }
            }
        } else {
            for (std::int32_t i = 0; i < shape.length; ++i) {
                const std::string ep = temp();
                line(ep + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " +
                     std::to_string(i));
                line("store " + elem_ty + ' ' + vals[static_cast<std::size_t>(i)] + ", ptr " + ep);
            }
        }
        return;
    }
    if (owns_type(type)) {
        const std::string object = owned_new(count, "null", "null", ins.pos);
        for (std::int32_t i = 0; i < count; ++i) {
            store_child(object, i, shape.element, ins.args[i]);
        }
        place_owned(ins.dst, type, object);
        return;
    }
    forbid_class_c_alloc(ins.pos, "boxed array");
    ctx_.runtime.array_new = true;
    using salus::native::ArrayElement;
    const auto element = is_boxed_copy_array(shape.element) ? ArrayElement::NestedArray :
                         is_counted_text(shape.element) ? ArrayElement::SharedText : ArrayElement::Scalar;
    const std::string args = "i32 " + std::to_string(count) + ", i32 " +
        std::to_string(static_cast<std::int32_t>(element));
    std::string handle;
    if (ctx_.repl) {
        handle = throwing_call("ptr", "@salus_array_new", args);
    } else {
        handle = temp();
        line(handle + " = call ptr @salus_array_new(" + args + ")");
    }
    for (std::int32_t i = 0; i < count; ++i) {
        const Index src = arg(ins, i);
        if (slot_type(src) != shape.element) {
            invalid("array element type mismatch");
        }
        const std::string value = load_value(src);
        if (is_counted(shape.element)) retain(value, shape.element); // 물리 셀마다 소유 참조 하나를 둔다.
        const std::string cell = array_at(handle, std::to_string(i));
        line("store " + val_llvm_type(shape.element) + ' ' + value + ", ptr " + cell);
    }
    assign(ins.dst, type, handle, true);
}

void FunctionEmitter::index_array(const Instruction& ins) {
    if (ins.args.size() != 2) {
        invalid("array index takes exactly two operands");
    }
    const Index array = arg(ins, 0);
    const Index index = arg(ins, 1);
    const Type raw_array_type = slot_type(array);
    const bool from_ref = raw_array_type.kind == Type::Ref;
    const Type array_type = from_ref ? ctx_.module.refs.at(raw_array_type.shape).element : raw_array_type;
    const ArrayShape& shape = shape_of(ctx_.module, array_type);
    if (slot_type(index) != Type::I32) {
        invalid("array index must be i32");
    }
    if (ins.dst != none && slot_type(ins.dst) != shape.element) {
        invalid("array index result type mismatch");
    }
    const std::string position = load(index);
    if (ctx_.unboxed.is_unboxed_array(array_type)) {
        const std::string in_bounds = temp();
        line(in_bounds + " = icmp ult i32 " + position + ", " + std::to_string(shape.length));
        check(in_bounds, ins.pos, "panic.index", "array index out of bounds");
        if (ins.dst == none) return;
        if (ins.op == Op::TakeElement && (!owns_type(array_type) || from_ref)) {
            invalid("taking an element requires a move-only array");
        }
        const std::string cell = temp();
        line(cell + " = getelementptr inbounds " + ctx_.unboxed.arrays[array_type.shape].llvm_type + ", ptr " +
             (from_ref ? load(array) : unboxed_ptr(array)) + ", i32 0, i32 " + position);
        if (is_unboxed_borrowed_slot(ins.dst)) {
            if (ins.op == Op::TakeElement) invalid("cannot take an element into a borrowed slot");
            store_borrowed_ptr(ins.dst, cell);
            return;
        }
        if (ctx_.unboxed.is_unboxed(shape.element)) {
            if (ins.op != Op::TakeElement && ctx_.unboxed.type_needs_drop(shape.element)) {
                invalid("cannot copy a needs_drop array element into an owned slot");
            }
            emit_unboxed_copy(slot_name(ins.dst), cell, shape.element);
            if (ins.op == Op::TakeElement && ctx_.unboxed.type_needs_drop(shape.element)) {
                emit_clear_unboxed_at(cell, shape.element);
            }
            return;
        }
        const std::string value = temp();
        line(value + " = load " + val_llvm_type(shape.element) + ", ptr " + cell);
        assign(ins.dst, shape.element, value, false);
        return;
    }
    std::string handle;
    if (from_ref) {
        const std::string ref_ptr = load(array);
        handle = temp();
        line(handle + " = load ptr, ptr " + ref_ptr);
    } else {
        handle = load(array);
    }
    const std::string in_bounds = temp();
    line(in_bounds + " = icmp ult i32 " + position + ", " + std::to_string(shape.length));
    check(in_bounds, ins.pos, "panic.index", "array index out of bounds");
    if (ins.dst == none) {
        return;
    }
    if (owns_type(array_type)) {
        if (from_ref && ins.op == Op::TakeElement) invalid("cannot take an element through a reference");
        const std::string cell = owned_cell(handle, position);
        if (is_unboxed_borrowed_slot(ins.dst)) {
            if (ins.op == Op::TakeElement) invalid("cannot take an element into a borrowed slot");
            store_borrowed_ptr(ins.dst, cell);
            return;
        }
        const std::string value = temp();
        line(value + " = load " + val_llvm_type(shape.element) + ", ptr " + cell);
        if (ins.op == Op::TakeElement) {
            if (ctx_.unboxed.is_unboxed(shape.element)) {
                store_unboxed_owned(ins.dst, shape.element, value);
            } else {
                line("store ptr null, ptr " + cell);
                place_owned(ins.dst, shape.element, value);
            }
        } else {
            if (ctx_.unboxed.is_unboxed(shape.element)) store_unboxed_owned(ins.dst, shape.element, value);
            else store(ins.dst, shape.element, value); // 수신자가 해제될 때까지 빌린 상태다.
        }
        return;
    }
    if (ins.op == Op::TakeElement) invalid("taking an element requires a move-only array");
    const std::string cell = array_at(handle, position);
    if (is_unboxed_borrowed_slot(ins.dst)) {
        store_borrowed_ptr(ins.dst, cell);
        return;
    }
    const std::string value = temp();
    line(value + " = load " + val_llvm_type(shape.element) + ", ptr " + cell);
    if (ctx_.unboxed.is_unboxed(shape.element)) {
        store_unboxed_owned(ins.dst, shape.element, value);
    } else {
        assign(ins.dst, shape.element, value, false);
    }
}

void FunctionEmitter::array_set(const Instruction& ins) {
    if (ins.args.size() != 3) {
        invalid("array set takes exactly three operands");
    }
    const Index array = arg(ins, 0);
    const Index index = arg(ins, 1);
    const Index val_slot = arg(ins, 2);
    const Type array_type = slot_type(array);
    const ArrayShape& shape = shape_of(ctx_.module, array_type);
    if (slot_type(index) != Type::I32 || slot_type(val_slot) != shape.element) {
        invalid("array set operand type mismatch");
    }
    const std::string position = load(index);
    const std::string in_bounds = temp();
    line(in_bounds + " = icmp ult i32 " + position + ", " + std::to_string(shape.length));
    check(in_bounds, ins.pos, "panic.index", "array index out of bounds");
    if (ctx_.unboxed.is_unboxed_array(array_type)) {
        const std::string& arr_ty = ctx_.unboxed.arrays[array_type.shape].llvm_type;
        std::string dst_ptr;
        if (owns_type(array_type)) {
            dst_ptr = unboxed_ptr(array);
        } else {
            if (ins.dst == none || slot_type(ins.dst) != array_type) {
                invalid("copy array set requires matching destination slot");
            }
            if (ins.dst != array) {
                emit_unboxed_copy(slot_name(ins.dst), unboxed_ptr(array), array_type);
            }
            dst_ptr = slot_name(ins.dst);
        }
        const std::string cell = temp();
        line(cell + " = getelementptr inbounds " + arr_ty + ", ptr " + dst_ptr + ", i32 0, i32 " + position);
        if (ctx_.unboxed.type_needs_drop(shape.element)) {
            const std::string old_ptr = "%unbox.old." + std::to_string(current_pc_);
            emit_unboxed_copy(old_ptr, cell, shape.element);
            hit("mir.bind", ins.pos);
            const std::string vp = unboxed_ptr(val_slot);
            emit_unboxed_copy(cell, vp, shape.element);
            emit_clear_unboxed_at(vp, shape.element);
            emit_drop_unboxed_at(old_ptr, shape.element, false);
            return;
        }
        if (ctx_.unboxed.is_unboxed(shape.element)) {
            hit("mir.bind", ins.pos);
            emit_unboxed_copy(cell, unboxed_ptr(val_slot), shape.element);
            return;
        }
        const std::string next = load_value(val_slot);
        hit("mir.bind", ins.pos);
        line("store " + val_llvm_type(shape.element) + ' ' + next + ", ptr " + cell);
        return;
    }
    const std::string next = load_value(val_slot);
    const std::string handle = load(array);
    if (owns_type(array_type)) {
        const std::string cell = owned_cell(handle, position);
        const bool boxed_owned_elem = owns_type(shape.element) && !ctx_.unboxed.is_unboxed(shape.element);
        std::string old;
        if (boxed_owned_elem || is_counted(shape.element)) {
            old = temp();
            line(old + " = load ptr, ptr " + cell);
        }
        if (is_counted(shape.element)) retain(next, shape.element);
        hit("mir.bind", ins.pos);
        line("store " + val_llvm_type(shape.element) + ' ' + next + ", ptr " + cell);
        if (boxed_owned_elem) {
            clear(val_slot);
            drop_owned(old);
        } else if (is_counted(shape.element)) {
            release(old, shape.element);
        }
        return;
    }
    if (ins.dst == none || slot_type(ins.dst) != array_type) {
        invalid("copy array set requires matching destination slot");
    }
    forbid_class_c_alloc(ins.pos, "array copy-on-write allocation");
    ctx_.runtime.array_for_write = true;
    const std::string args = "ptr " + handle + ", i32 " + std::to_string(shape.length) +
                             ", i32 " + (ins.dst == array ? "1" : "0");
    std::string writable;
    if (ctx_.repl) {
        writable = throwing_call("ptr", "@salus_array_for_write", args);
    } else {
        writable = temp();
        line(writable + " = call ptr @salus_array_for_write(" + args + ")");
    }
    const std::string cell = array_at(writable, position);
    std::string old;
    if (is_counted(shape.element)) {
        old = temp();
        line(old + " = load ptr, ptr " + cell);
        retain(next, shape.element);
    }
    hit("mir.bind", ins.pos);
    line("store " + val_llvm_type(shape.element) + ' ' + next + ", ptr " + cell);
    if (is_counted(shape.element)) {
        release(old, shape.element);
    }
    assign(ins.dst, array_type, writable, true);
}

void FunctionEmitter::array_detach(const Instruction& ins) {
    if (ins.args.size() != 1) {
        invalid("array detach takes exactly one operand");
    }
    const Index src = arg(ins, 0);
    const Type arr_type = slot_type(src);
    const ArrayShape& shape = shape_of(ctx_.module, arr_type);
    if (ctx_.unboxed.is_unboxed_array(arr_type)) {
        if (ins.dst != none && ins.dst != src) {
            emit_unboxed_copy(slot_name(ins.dst), unboxed_ptr(src), arr_type);
        }
        return;
    }
    if (owns_type(arr_type)) {
        if (ins.dst != none && ins.dst != src) {
            store(ins.dst, arr_type, load(src));
        }
        return;
    }
    forbid_class_c_alloc(ins.pos, "array copy-on-write allocation");
    ctx_.runtime.array_for_write = true;
    const std::string handle = load(src);
    const std::string args = "ptr " + handle + ", i32 " + std::to_string(shape.length) +
                             ", i32 " + (ins.dst == src ? "1" : "0");
    std::string writable;
    if (ctx_.repl) {
        writable = throwing_call("ptr", "@salus_array_for_write", args);
    } else {
        writable = temp();
        line(writable + " = call ptr @salus_array_for_write(" + args + ")");
    }
    assign(ins.dst, arr_type, writable, true);
}

void FunctionEmitter::make_slice(const Instruction& ins) {
    if (ins.args.size() != 3) {
        invalid("make slice takes three operands");
    }
    const Index base = arg(ins, 0);
    const Index lo_slot = arg(ins, 1);
    const Index hi_slot = arg(ins, 2);
    if (slot_type(lo_slot) != Type::I32 || slot_type(hi_slot) != Type::I32) {
        invalid("slice bounds must be i32");
    }
    const Type raw_base_type = slot_type(base);
    const bool from_ref = raw_base_type.kind == Type::Ref;
    const Type base_type = from_ref ? ctx_.module.refs.at(raw_base_type.shape).element : raw_base_type;
    const bool inclusive = (ins.integer & 1) != 0;
    const std::string lo = load(lo_slot);
    const std::string hi = load(hi_slot);

    const auto check_and_len = [&](const std::string& base_len_val) -> std::string {
        const std::string lo_nonneg = temp();
        const std::string hi_ge_lo = temp();
        const std::string lo_hi_ok = temp();
        const std::string hi_ok = temp();
        const std::string ok = temp();
        line(lo_nonneg + " = icmp sge i32 " + lo + ", 0");
        line(hi_ge_lo + " = icmp sge i32 " + hi + ", " + lo);
        line(lo_hi_ok + " = and i1 " + lo_nonneg + ", " + hi_ge_lo);
        line(hi_ok + " = icmp " + std::string(inclusive ? "slt " : "sle ") + "i32 " + hi + ", " + base_len_val);
        line(ok + " = and i1 " + lo_hi_ok + ", " + hi_ok);
        check(ok, ins.pos, "panic.index", "slice range out of bounds");
        const std::string diff = temp();
        line(diff + " = sub nsw i32 " + hi + ", " + lo);
        if (!inclusive) return diff;
        const std::string new_len = temp();
        line(new_len + " = add nsw i32 " + diff + ", 1");
        return new_len;
    };

    std::string new_len;
    std::string data;
    std::string stride;
    if (base_type.kind == Type::Slice) {
        if (base_type.shape >= ctx_.module.slices.size()) invalid("slice shape index out of range");
        const std::string parent = load(base);
        const std::string parent_data = temp();
        const std::string parent_len = temp();
        stride = temp();
        line(parent_data + " = extractvalue { ptr, i32, i32 } " + parent + ", 0");
        line(parent_len + " = extractvalue { ptr, i32, i32 } " + parent + ", 1");
        line(stride + " = extractvalue { ptr, i32, i32 } " + parent + ", 2");
        new_len = check_and_len(parent_len);
        const std::string lo64 = temp();
        const std::string stride64 = temp();
        const std::string off = temp();
        const std::string shifted = temp();
        const std::string is_empty = temp();
        data = temp();
        line(lo64 + " = zext i32 " + lo + " to i64");
        line(stride64 + " = zext i32 " + stride + " to i64");
        line(off + " = mul i64 " + lo64 + ", " + stride64);
        line(shifted + " = getelementptr i8, ptr " + parent_data + ", i64 " + off);
        line(is_empty + " = icmp eq i32 " + new_len + ", 0");
        line(data + " = select i1 " + is_empty + ", ptr null, ptr " + shifted);
    } else if (base_type.kind == Type::Array && ctx_.unboxed.is_unboxed_array(base_type)) {
        const ArrayShape& ash = shape_of(ctx_.module, base_type);
        new_len = check_and_len(std::to_string(ash.length));
        const std::string base_ptr = from_ref ? load(base) : unboxed_ptr(base);
        const std::string elem_ty = val_llvm_type(ash.element);
        const std::string sp = temp();
        const std::string stride64 = temp();
        stride = temp();
        const std::string lo64 = temp();
        const std::string off = temp();
        const std::string shifted = temp();
        const std::string is_empty = temp();
        data = temp();
        line(sp + " = getelementptr " + elem_ty + ", ptr null, i32 1");
        line(stride64 + " = ptrtoint ptr " + sp + " to i64");
        line(stride + " = trunc i64 " + stride64 + " to i32");
        line(lo64 + " = zext i32 " + lo + " to i64");
        line(off + " = mul i64 " + lo64 + ", " + stride64);
        line(shifted + " = getelementptr i8, ptr " + base_ptr + ", i64 " + off);
        line(is_empty + " = icmp eq i32 " + new_len + ", 0");
        line(data + " = select i1 " + is_empty + ", ptr null, ptr " + shifted);
    } else if (base_type.kind == Type::Array && !owns_type(base_type)) {
        const ArrayShape& ash = shape_of(ctx_.module, base_type);
        new_len = check_and_len(std::to_string(ash.length));
        std::string handle;
        if (from_ref) {
            const std::string ref_ptr = load(base);
            handle = temp();
            line(handle + " = load ptr, ptr " + ref_ptr);
        } else {
            handle = load(base);
        }
        ctx_.runtime.array_slice = true;
        data = temp();
        stride = temp();
        line(data + " = call ptr @salus_array_slice_data(ptr " + handle + ", i32 " + lo + ", i32 " + new_len + ")");
        line(stride + " = call i32 @salus_array_slice_stride(ptr " + handle + ")");
    } else {
        std::string base_len;
        std::string handle;
        if (from_ref) {
            const std::string ref_ptr = load(base);
            handle = temp();
            line(handle + " = load ptr, ptr " + ref_ptr);
        } else {
            handle = load(base);
        }
        if (base_type.kind == Type::Array) {
            base_len = std::to_string(shape_of(ctx_.module, base_type).length);
        } else {
            const auto& sh = structure_of(ctx_.module, base_type);
            if (!sh.vector_element) invalid("slice base must be array, Vec, or slice");
            base_len = vector_length(handle);
        }
        new_len = check_and_len(base_len);
        ctx_.runtime.object_slice = true;
        data = temp();
        stride = temp();
        line(data + " = call ptr @salus_object_slice_data(ptr " + handle + ", i32 " + lo + ", i32 " + new_len + ")");
        line(stride + " = call i32 @salus_object_slice_stride()");
    }
    if (ins.dst == none) return;
    const Type dst_type = slot_type(ins.dst);
    if (dst_type.kind != Type::Slice || dst_type.shape >= ctx_.module.slices.size()) {
        invalid("make slice destination must be slice");
    }
    const std::string s0 = temp();
    const std::string s1 = temp();
    const std::string packed = temp();
    line(s0 + " = insertvalue { ptr, i32, i32 } poison, ptr " + data + ", 0");
    line(s1 + " = insertvalue { ptr, i32, i32 } " + s0 + ", i32 " + new_len + ", 1");
    line(packed + " = insertvalue { ptr, i32, i32 } " + s1 + ", i32 " + stride + ", 2");
    store(ins.dst, dst_type, packed);
}

void FunctionEmitter::slice_len(const Instruction& ins) {
    if (ins.args.size() != 1) invalid("slice len takes one operand");
    const Index sl = arg(ins, 0);
    const Type sl_type = slot_type(sl);
    if (sl_type.kind != Type::Slice || sl_type.shape >= ctx_.module.slices.size()) {
        invalid("slice len requires slice operand");
    }
    if (ins.dst == none) return;
    const std::string sv = load(sl);
    const std::string len = temp();
    line(len + " = extractvalue { ptr, i32, i32 } " + sv + ", 1");
    store(ins.dst, Type::I32, len);
}

void FunctionEmitter::slice_index(const Instruction& ins) {
    if (ins.args.size() != 2) invalid("slice index takes two operands");
    const Index sl = arg(ins, 0);
    const Index idx_slot = arg(ins, 1);
    const Type sl_type = slot_type(sl);
    if (sl_type.kind != Type::Slice || sl_type.shape >= ctx_.module.slices.size()) {
        invalid("slice index requires slice operand");
    }
    if (slot_type(idx_slot) != Type::I32) invalid("slice index must be i32");
    const Type elem = ctx_.module.slices[sl_type.shape].element;
    if (ins.dst != none && slot_type(ins.dst) != elem) invalid("slice index result type mismatch");
    const std::string sv = load(sl);
    const std::string pos = load(idx_slot);
    const std::string len = temp();
    const std::string in_bounds = temp();
    line(len + " = extractvalue { ptr, i32, i32 } " + sv + ", 1");
    line(in_bounds + " = icmp ult i32 " + pos + ", " + len);
    check(in_bounds, ins.pos, "panic.index", "slice index out of bounds");
    if (ins.dst == none) return;
    const std::string data = temp();
    const std::string stride = temp();
    const std::string pos64 = temp();
    const std::string stride64 = temp();
    const std::string off = temp();
    const std::string cell = temp();
    line(data + " = extractvalue { ptr, i32, i32 } " + sv + ", 0");
    line(stride + " = extractvalue { ptr, i32, i32 } " + sv + ", 2");
    line(pos64 + " = zext i32 " + pos + " to i64");
    line(stride64 + " = zext i32 " + stride + " to i64");
    line(off + " = mul i64 " + pos64 + ", " + stride64);
    line(cell + " = getelementptr inbounds i8, ptr " + data + ", i64 " + off);
    if (is_unboxed_borrowed_slot(ins.dst)) {
        store_borrowed_ptr(ins.dst, cell);
        return;
    }
    if (ctx_.unboxed.is_unboxed(elem)) {
        emit_unboxed_copy(slot_name(ins.dst), cell, elem);
        return;
    }
    const std::string val = temp();
    line(val + " = load " + val_llvm_type(elem) + ", ptr " + cell);
    if (owns_type(elem)) {
        store(ins.dst, elem, val);
    } else {
        assign(ins.dst, elem, val, false);
    }
}

void FunctionEmitter::slice_set(const Instruction& ins) {
    if (ins.args.size() != 3) invalid("slice set takes three operands");
    const Index sl = arg(ins, 0);
    const Index idx_slot = arg(ins, 1);
    const Index val_slot = arg(ins, 2);
    const Type sl_type = slot_type(sl);
    if (sl_type.kind != Type::Slice || sl_type.shape >= ctx_.module.slices.size()) {
        invalid("slice set requires slice operand");
    }
    const Type elem = ctx_.module.slices[sl_type.shape].element;
    if (slot_type(idx_slot) != Type::I32 || slot_type(val_slot) != elem) {
        invalid("slice set operand type mismatch");
    }
    const std::string sv = load(sl);
    const std::string pos = load(idx_slot);
    const std::string len = temp();
    const std::string in_bounds = temp();
    line(len + " = extractvalue { ptr, i32, i32 } " + sv + ", 1");
    line(in_bounds + " = icmp ult i32 " + pos + ", " + len);
    check(in_bounds, ins.pos, "panic.index", "slice index out of bounds");
    const std::string data = temp();
    const std::string stride = temp();
    const std::string pos64 = temp();
    const std::string stride64 = temp();
    const std::string off = temp();
    const std::string cell = temp();
    line(data + " = extractvalue { ptr, i32, i32 } " + sv + ", 0");
    line(stride + " = extractvalue { ptr, i32, i32 } " + sv + ", 2");
    line(pos64 + " = zext i32 " + pos + " to i64");
    line(stride64 + " = zext i32 " + stride + " to i64");
    line(off + " = mul i64 " + pos64 + ", " + stride64);
    line(cell + " = getelementptr inbounds i8, ptr " + data + ", i64 " + off);
    if (ctx_.unboxed.type_needs_drop(elem)) {
        const std::string old_ptr = "%unbox.old." + std::to_string(current_pc_);
        emit_unboxed_copy(old_ptr, cell, elem);
        hit("mir.bind", ins.pos);
        const std::string vp = unboxed_ptr(val_slot);
        emit_unboxed_copy(cell, vp, elem);
        emit_clear_unboxed_at(vp, elem);
        emit_drop_unboxed_at(old_ptr, elem, false);
        return;
    }
    if (ctx_.unboxed.is_unboxed(elem)) {
        hit("mir.bind", ins.pos);
        emit_unboxed_copy(cell, unboxed_ptr(val_slot), elem);
        return;
    }
    const std::string next = load_value(val_slot);
    const bool boxed_owned_elem = owns_type(elem) && !ctx_.unboxed.is_unboxed(elem);
    const bool counted_elem = is_counted(elem);
    std::string old;
    if (boxed_owned_elem || counted_elem) {
        old = temp();
        line(old + " = load ptr, ptr " + cell);
    }
    if (counted_elem) retain(next, elem);
    hit("mir.bind", ins.pos);
    line("store " + val_llvm_type(elem) + ' ' + next + ", ptr " + cell);
    if (boxed_owned_elem) {
        clear(val_slot);
        drop_owned(old);
    } else if (counted_elem) {
        release(old, elem);
    }
}

void FunctionEmitter::make_struct(const Instruction& ins) {
    if (ins.dst == none) {
        invalid("struct constructor without destination slot");
    }
    const Type type = slot_type(ins.dst);
    const StructShape& shape = structure_of(ctx_.module, type);
    const auto& fields = shape.layout(ins.integer);
    if (ins.args.size() != fields.size()) {
        invalid("struct initializer count does not match its shape");
    }
    if (ctx_.unboxed.is_unboxed_struct(type)) {
        const auto& st = ctx_.unboxed.structs[type.shape];
        const std::string dst_ptr = slot_name(ins.dst);
        if (st.is_enum || st.repr_c || fields.empty()) {
            line("store " + st.llvm_type + " zeroinitializer, ptr " + dst_ptr);
        }
        const std::string& gep_ty =
            st.is_enum ? st.variant_types.at(static_cast<std::size_t>(ins.integer)) : st.llvm_type;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            const Index src = ins.args[i];
            if (slot_type(src) != fields[i]) invalid("aggregate member type mismatch");
            const std::string fp = temp();
            line(fp + " = getelementptr inbounds " + gep_ty + ", ptr " + dst_ptr + ", i32 0, i32 " +
                 std::to_string(i));
            if (ctx_.unboxed.is_unboxed(fields[i])) {
                const std::string sp = unboxed_ptr(src);
                emit_unboxed_copy(fp, sp, fields[i]);
                if (ctx_.unboxed.type_needs_drop(fields[i])) {
                    emit_clear_unboxed_at(sp, fields[i]);
                }
            } else {
                std::string v = load_value(src);
                std::string fty = val_llvm_type(fields[i]);
                if (st.repr_c && fields[i] == Type::Bool) {
                    const std::string widened = temp();
                    line(widened + " = zext i1 " + v + " to i8");
                    v = widened;
                    fty = "i8";
                }
                line("store " + fty + ' ' + v + ", ptr " + fp);
            }
        }
        if (shape.destructor != none) {
            const std::string flag_ptr = temp();
            line(flag_ptr + " = getelementptr inbounds " + st.llvm_type + ", ptr " + dst_ptr + ", i32 0, i32 " +
                 std::to_string(st.live_flag_index));
            line("store i8 1, ptr " + flag_ptr);
        }
        return;
    }
    std::string destructor = "null";
    std::string drop_hit = "null";
    if (shape.destructor != none) {
        if (shape.destructor >= ctx_.module.functions.size()) {
            invalid("destructor index out of range");
        }
        destructor = destructor_symbol(shape.destructor);
        if (ctx_.hits && ctx_.located()) {
            const std::uint32_t file = ctx_.file_of(ins.pos);
            ctx_.runtime.drop_hit_files.insert(file);
            drop_hit = std::string(kDropHit) + '.' + std::to_string(file);
        } else if (ctx_.hits) {
            drop_hit = std::string(kDropHit);
        }
    }
    if (shape.is_box) {
        forbid_class_c_alloc(ins.pos, "Box::new");
    }
    const std::string object =
        owned_new(static_cast<std::int32_t>(fields.size()), destructor, drop_hit, ins.pos, shape.destructor);
    for (std::size_t i = 0; i < fields.size(); ++i) {
        store_child(object, static_cast<std::int32_t>(i), fields[i], ins.args[i]);
    }
    place_owned(ins.dst, type, object);
}

void FunctionEmitter::vector_operation(const Instruction& ins) {
    const Index receiver = arg(ins, 0);
    const auto& shape = structure_of(ctx_.module, slot_type(receiver));
    if (!shape.vector_element) invalid("vector operation requires a Vec receiver");
    const std::string object = load(receiver);
    if (ins.op == Op::VecLen) {
        store(ins.dst, Type::I32, vector_length(object));
        return;
    }
    if (ins.op == Op::VecRetainFinish) {
        ctx_.runtime.vector_retain = true;
        line("call void @salus_vector_retain_finish(ptr " + object + ")");
        return;
    }
    const Type element = *shape.vector_element;
    const bool boxed_owned_elem = owns_type(element) && !ctx_.unboxed.is_unboxed(element);
    const Index src = arg(ins, 1);
    if (ins.op == Op::VecRetainKeep) {
        if (slot_type(src) != Type::I32) invalid("vector retain index type mismatch");
        ctx_.runtime.vector_retain = true;
        line("call void @salus_vector_retain_keep(ptr " + object + ", i32 " + load(src) + ")");
        return;
    }
    if (ins.op == Op::VecSet) {
        const Index idx_slot = arg(ins, 1);
        const Index val_slot = arg(ins, 2);
        if (slot_type(idx_slot) != Type::I32 || slot_type(val_slot) != element)
            invalid("vector set operand type mismatch");
        const std::string index = load(idx_slot);
        const std::string length = vector_length(object);
        const std::string in_bounds = temp();
        line(in_bounds + " = icmp ult i32 " + index + ", " + length);
        check(in_bounds, ins.pos, "panic.index", vector_index_error);
        const std::string cell = owned_cell(object, index);
        const std::string next = load_value(val_slot);
        std::string old;
        if (boxed_owned_elem || is_counted(element)) {
            old = temp();
            line(old + " = load ptr, ptr " + cell);
        }
        if (is_counted(element)) retain(next, element);
        hit("mir.bind", ins.pos);
        line("store " + val_llvm_type(element) + ' ' + next + ", ptr " + cell);
        if (boxed_owned_elem) {
            clear(val_slot);
            drop_owned(old);
        } else if (is_counted(element)) {
            release(old, element);
        }
        return;
    }
    const bool reject = ins.op == Op::VecRetainReject;
    const bool remove = ins.op == Op::VecRemove;
    const bool swap_remove = ins.op == Op::VecSwapRemove;
    if (ins.op == Op::VecElement || ins.op == Op::VecIndex || remove || swap_remove || reject) {
        if (slot_type(src) != Type::I32 || (ins.dst != none && slot_type(ins.dst) != element))
            invalid("vector index or element type mismatch");
        const bool moves = remove || swap_remove || reject;
        const std::string index = load(src);
        // 부호 없는 비교라 음수 첨자도 범위 밖으로 걸린다.
        if (remove || swap_remove || ins.op == Op::VecIndex) {
            const std::string length = vector_length(object);
            const std::string in_bounds = temp();
            line(in_bounds + " = icmp ult i32 " + index + ", " + length);
            check(in_bounds, ins.pos, "panic.index", vector_index_error);
        }
        const std::string cell = owned_cell(object, index);
        if (ins.dst != none && is_unboxed_borrowed_slot(ins.dst)) {
            if (moves) invalid("cannot move vector element into borrowed slot");
            store_borrowed_ptr(ins.dst, cell);
            return;
        }
        std::string value;
        const bool needs_discard_drop = ins.dst == none && moves && (boxed_owned_elem || is_counted(element));
        if (ins.dst != none || needs_discard_drop) {
            value = temp();
            line(value + " = load " + val_llvm_type(element) + ", ptr " + cell);
        }
        if (swap_remove) {
            ctx_.runtime.vector_swap_erase = true;
            line("call void @salus_vector_swap_erase(ptr " + object + ", i32 " + index + ")");
        } else if (remove) {
            ctx_.runtime.vector_erase = true;
            line("call void @salus_vector_erase(ptr " + object + ", i32 " + index + ")");
        } else if (reject) {
            ctx_.runtime.vector_retain = true;
            line("call void @salus_vector_retain_reject(ptr " + object + ", i32 " + index + ")");
        }
        if (ins.dst == none) {
            if (boxed_owned_elem && moves) drop_owned(value);
            else if (is_counted(element) && moves) release(value, element);
            return;
        }
        if (ctx_.unboxed.is_unboxed(element)) store_unboxed_owned(ins.dst, element, value);
        else if (moves && owns_type(element)) place_owned(ins.dst, element, value);
        else assign(ins.dst, element, value, moves);
        return;
    }
    if (slot_type(src) != element) invalid("vector element type mismatch");
    using salus::native::OwnedChild;
    const OwnedChild kind = child_kind_of(element);
    forbid_class_c_alloc(ins.pos, "Vec::push");
    ctx_.runtime.vector_append = true;
    const std::string cell = temp();
    line(cell + " = call ptr @salus_vector_append(ptr " + object + ", i32 " +
         std::to_string(static_cast<std::int32_t>(kind)) + ")");
    const std::string ok = temp();
    line(ok + " = icmp ne ptr " + cell + ", null");
    // 할당에 실패하면 원래 슬롯이 원소를 계속 소유한다.
    check(ok, ins.pos, "panic.vector", vector_growth_error);
    const std::string value = load_value(src);
    if (is_counted(element)) retain(value, element);
    line("store " + val_llvm_type(element) + ' ' + value + ", ptr " + cell);
    if (boxed_owned_elem) clear(src);
}

std::string FunctionEmitter::vector_length(const std::string& object) {
    ctx_.runtime.vector_len = true;
    const std::string length = temp();
    line(length + " = call i32 @salus_vector_len(ptr " + object + ")");
    return length;
}

void FunctionEmitter::field(const Instruction& ins) {
    const Index src = arg(ins, 0);
    const Type raw_src_type = slot_type(src);
    const bool from_ref = raw_src_type.kind == Type::Ref;
    const Type src_type = from_ref ? ctx_.module.refs.at(raw_src_type.shape).element : raw_src_type;
    const auto& shape = structure_of(ctx_.module, src_type);
    const Type type = shape.layout(ins.integer).at(ins.target);
    std::string cell;
    bool repr_c_bool = false;
    if (ctx_.unboxed.is_unboxed_struct(src_type)) {
        const auto& st = ctx_.unboxed.structs[src_type.shape];
        const std::string& gep_ty =
            st.is_enum ? st.variant_types.at(static_cast<std::size_t>(ins.integer)) : st.llvm_type;
        repr_c_bool = st.repr_c && type == Type::Bool;
        const std::string struct_ptr = from_ref ? load(src) : unboxed_ptr(src);
        cell = temp();
        line(cell + " = getelementptr inbounds " + gep_ty + ", ptr " + struct_ptr + ", i32 0, i32 " +
             std::to_string(ins.target));
    } else {
        std::string obj_handle;
        if (from_ref) {
            const std::string ref_ptr = load(src);
            obj_handle = temp();
            line(obj_handle + " = load ptr, ptr " + ref_ptr);
        } else {
            obj_handle = load(src);
        }
        cell = owned_cell(obj_handle, std::to_string(ins.target));
    }
    if (ins.dst == none) return;
    if (is_unboxed_borrowed_slot(ins.dst)) {
        if (ins.op == Op::TakeField) invalid("cannot take a field into a borrowed slot");
        store_borrowed_ptr(ins.dst, cell);
        return;
    }
    if (ctx_.unboxed.is_unboxed(type)) {
        if (ins.op != Op::TakeField && ctx_.unboxed.type_needs_drop(type)) {
            invalid("cannot copy a needs_drop field into an owned slot");
        }
        emit_unboxed_copy(slot_name(ins.dst), cell, type);
        if (ins.op == Op::TakeField && ctx_.unboxed.type_needs_drop(type)) {
            emit_clear_unboxed_at(cell, type);
        }
        return;
    }
    const std::string mem_ty = repr_c_bool ? std::string("i8") : val_llvm_type(type);
    const std::string raw = temp();
    line(raw + " = load " + mem_ty + ", ptr " + cell);
    std::string value = raw;
    if (repr_c_bool) {
        value = temp();
        line(value + " = icmp ne i8 " + raw + ", 0");
    }
    if (ins.op == Op::TakeField) {
        if (!owns_type(type)) invalid("taking a field requires a move-only type");
        line("store ptr null, ptr " + cell);
        place_owned(ins.dst, type, value);
    } else {
        assign(ins.dst, type, value, false); // 이동 전용 필드를 빌리거나 공유 복사 배열을 retain한다.
    }
}

void FunctionEmitter::store_field(const Instruction& ins) {
    const Index receiver = arg(ins, 0);
    const Index source = arg(ins, 1);
    const Type raw_rec_type = slot_type(receiver);
    const bool from_ref = raw_rec_type.kind == Type::Ref;
    const Type rec_type = from_ref ? ctx_.module.refs.at(raw_rec_type.shape).element : raw_rec_type;
    const Type type = structure_of(ctx_.module, rec_type).fields.at(ins.target);
    if (slot_type(source) != type) invalid("field assignment type mismatch");
    if (ctx_.unboxed.is_unboxed_struct(rec_type)) {
        const auto& st = ctx_.unboxed.structs[rec_type.shape];
        const std::string struct_ptr = from_ref ? load(receiver) : unboxed_ptr(receiver);
        const std::string cell = temp();
        line(cell + " = getelementptr inbounds " + st.llvm_type + ", ptr " + struct_ptr +
             ", i32 0, i32 " + std::to_string(ins.target));
        if (ctx_.unboxed.type_needs_drop(type)) {
            const std::string old_ptr = "%unbox.old." + std::to_string(current_pc_);
            emit_unboxed_copy(old_ptr, cell, type);
            hit("mir.bind", ins.pos);
            const std::string sp = unboxed_ptr(source);
            emit_unboxed_copy(cell, sp, type);
            emit_clear_unboxed_at(sp, type);
            emit_drop_unboxed_at(old_ptr, type, false);
            return;
        }
        if (ctx_.unboxed.is_unboxed(type)) {
            hit("mir.bind", ins.pos);
            emit_unboxed_copy(cell, unboxed_ptr(source), type);
            return;
        }
        std::string next = load_value(source);
        std::string fty = val_llvm_type(type);
        if (st.repr_c && type == Type::Bool) {
            const std::string widened = temp();
            line(widened + " = zext i1 " + next + " to i8");
            next = widened;
            fty = "i8";
        }
        hit("mir.bind", ins.pos);
        line("store " + fty + ' ' + next + ", ptr " + cell);
        return;
    }
    std::string obj_handle;
    if (from_ref) {
        const std::string ref_ptr = load(receiver);
        obj_handle = temp();
        line(obj_handle + " = load ptr, ptr " + ref_ptr);
    } else {
        obj_handle = load(receiver);
    }
    const std::string cell = owned_cell(obj_handle, std::to_string(ins.target));
    const std::string next = load_value(source);
    const bool boxed_owned_field = owns_type(type) && !ctx_.unboxed.is_unboxed(type);
    std::string old;
    if (boxed_owned_field || is_counted(type)) {
        old = temp();
        line(old + " = load ptr, ptr " + cell);
    }
    if (is_counted(type)) retain(next, type);
    hit("mir.bind", ins.pos);
    line("store " + val_llvm_type(type) + ' ' + next + ", ptr " + cell);
    if (boxed_owned_field) {
        clear(source);
        drop_owned(old);
    } else if (is_counted(type)) {
        release(old, type);
    }
}

void FunctionEmitter::drop(const Instruction& ins) {
    for (Index slot : ins.args) {
        const Type t = slot_type(slot);
        if (!owns_type(t)) invalid("drop requires a move-only slot");
        if (ctx_.unboxed.is_unboxed(t)) {
            if (ctx_.unboxed.type_needs_drop(t) && !is_unboxed_borrowed_slot(slot)) {
                emit_drop_unboxed_at(slot_name(slot), t, false);
            }
            continue;
        }
        const std::string value = load(slot);
        clear(slot);
        drop_owned(value);
    }
}

PointParts FunctionEmitter::point_parts(const std::string& point) {
    PointParts parts;
    for (std::size_t axis = 0; axis < parts.size(); ++axis) {
        parts[axis] = temp();
        line(parts[axis] + " = extractvalue " + std::string(kPointType) + ' ' + point + ", " + std::to_string(axis));
    }
    return parts;
}

std::string FunctionEmitter::make_point_value(const PointParts& parts) {
    std::string point = "poison";
    for (std::size_t axis = 0; axis < parts.size(); ++axis) {
        const std::string next = temp();
        line(next + " = insertvalue " + std::string(kPointType) + ' ' + point + ", double " +
             parts[axis] + ", " + std::to_string(axis));
        point = next;
    }
    return point;
}

void FunctionEmitter::make_point(const Instruction& ins) {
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

void FunctionEmitter::affine_flip(const Instruction& ins) {
    if (!ins.args.empty()) invalid("affine constructor takes no operands");
    if (ins.dst == none) return;
    const Type type = slot_type(ins.dst);
    if (!is_affine(type)) invalid("affine constructor destination must be an affine");
    store(ins.dst, type, "false");
}

void FunctionEmitter::apply_affine(const Instruction& ins) {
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

void FunctionEmitter::distance(const Instruction& ins) {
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

} // namespace salus::mir::llvm_codegen
