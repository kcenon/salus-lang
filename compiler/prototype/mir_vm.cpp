#include "mir.hpp"

#include "i32.hpp"
#include "scalar_io.hpp"

#include <cmath>
#include <cstdint>
#include <memory>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace salus::mir {

namespace {

// Opaque protected bytes (Phi or PatientId). Deliberately distinct from the
// printable std::string so that print/audit/compare cannot accept it.
struct Protected {
    std::string bytes;
};

struct ArrayValue;
using ArrayHandle = std::shared_ptr<const ArrayValue>;

using Value = std::variant<std::monostate, std::int32_t, double, bool, std::string, Protected, ArrayHandle>;

// Immutable array. A repeated array stores at most one physical element
// regardless of its logical length; a literal array stores every element.
struct ArrayValue {
    std::vector<Value> elements;
};

struct Frame {
    const Function* function;
    std::vector<Value> slots;
    Index pc = 0;
    Index result_slot = none; // Caller slot receiving the return value.
};

class Machine {
public:
    Machine(const Module& module, std::ostream& out, std::ostream& audit, std::ostream* hits)
        : module_(module), out_(out), audit_(audit), hits_(hits) {}

    Value run();

private:
    const Module& module_;
    std::ostream& out_;
    std::ostream& audit_;
    std::ostream* hits_;
    std::vector<Frame> frames_;

    void hit(std::string_view event, Position pos) {
        if (hits_ == nullptr) {
            return;
        }
        out_.flush();
        *hits_ << "hit " << event << ' ' << pos.line << ':' << pos.column << '\n';
        hits_->flush();
    }

    [[noreturn]] void fail(Position pos, std::string message) {
        out_.flush();
        throw Diagnostic{pos, "E_RUNTIME", std::move(message)};
    }

    void push_frame(Index function_index, Index result_slot) {
        if (function_index >= module_.functions.size()) {
            throw std::logic_error("mir::run: call target out of range");
        }
        const Function& function = module_.functions[function_index];
        frames_.push_back(Frame{&function, std::vector<Value>(function.slots.size()), 0, result_slot});
    }

    static const Value& slot(const Frame& frame, Index index) {
        if (index >= frame.slots.size()) {
            throw std::logic_error("mir::run: slot index out of range");
        }
        return frame.slots[index];
    }

    static const Value& arg(const Frame& frame, const Instruction& inst, std::size_t i) {
        if (i >= inst.args.size()) {
            throw std::logic_error("mir::run: missing instruction operand");
        }
        return slot(frame, inst.args[i]);
    }

    static void store(Frame& frame, Index dst, Value value) {
        if (dst == none) {
            return;
        }
        if (dst >= frame.slots.size()) {
            throw std::logic_error("mir::run: destination slot out of range");
        }
        frame.slots[dst] = std::move(value);
    }

    template <typename T>
    static const T& as(const Value& value) {
        if (const T* p = std::get_if<T>(&value)) {
            return *p;
        }
        throw std::logic_error("mir::run: operand has unexpected type");
    }

    std::int32_t checked_i32(char op, std::int32_t left, std::int32_t right, Position pos) {
        try {
            return salus::eval_i32(op, left, right, pos);
        } catch (const Diagnostic&) {
            hit(op == '/' && right == 0 ? "panic.integer-div-zero" : "panic.integer-overflow", pos);
            out_.flush();
            throw;
        }
    }

    Value unary(const Instruction& inst, const Value& operand) {
        if (inst.text == "!") {
            return !as<bool>(operand);
        }
        if (inst.text == "+") {
            if (std::holds_alternative<std::int32_t>(operand) || std::holds_alternative<double>(operand)) {
                return operand;
            }
            throw std::logic_error("mir::run: unary + on non-numeric operand");
        }
        if (inst.text == "-") {
            if (const auto* i = std::get_if<std::int32_t>(&operand)) {
                return checked_i32('-', 0, *i, inst.pos);
            }
            return -as<double>(operand);
        }
        throw std::logic_error("mir::run: unsupported unary operator " + inst.text);
    }

    template <typename T>
    static Value compare(std::string_view op, const T& a, const T& b) {
        if (op == "==") return a == b;
        if (op == "!=") return a != b;
        if constexpr (std::is_same_v<T, std::int32_t> || std::is_same_v<T, double>) {
            if (op == "<") return a < b;
            if (op == "<=") return a <= b;
            if (op == ">") return a > b;
            if (op == ">=") return a >= b;
        }
        throw std::logic_error("mir::run: unsupported comparison " + std::string(op));
    }

    static bool is_arithmetic(std::string_view op) {
        return op == "+" || op == "-" || op == "*" || op == "/";
    }

    Value binary(const Instruction& inst, const Value& left, const Value& right) {
        const std::string& op = inst.text;
        if (is_arithmetic(op)) {
            hit("mir.arithmetic", inst.pos);
            const char c = op.front();
            if (const auto* a = std::get_if<std::int32_t>(&left)) {
                return checked_i32(c, *a, as<std::int32_t>(right), inst.pos);
            }
            const double a = as<double>(left);
            const double b = as<double>(right);
            double r = 0;
            switch (c) {
            case '+': r = a + b; break;
            case '-': r = a - b; break;
            case '*': r = a * b; break;
            default:
                if (b == 0) {
                    fail(inst.pos, "division by zero");
                }
                r = a / b;
                break;
            }
            if (!std::isfinite(r)) {
                fail(inst.pos, "numeric overflow: the result of `" + op + "` is not a finite f64");
            }
            return r;
        }
        if (!salus::is_comparison(op)) {
            throw std::logic_error("mir::run: unsupported binary operator " + op);
        }
        return std::visit(
            [&](const auto& a) -> Value {
                using T = std::decay_t<decltype(a)>;
                if constexpr (std::is_same_v<T, std::int32_t> || std::is_same_v<T, double> ||
                              std::is_same_v<T, bool> || std::is_same_v<T, std::string>) {
                    return compare<T>(op, a, as<T>(right));
                } else {
                    throw std::logic_error("mir::run: operands cannot be compared");
                }
            },
            left);
    }

    void print(const Instruction& inst, const Value& value) {
        if (!inst.text.empty() && !std::holds_alternative<double>(value)) {
            throw std::logic_error("mir::run: unit suffix on non-f64 print");
        }
        std::visit(
            [&](const auto& v) {
                using T = std::decay_t<decltype(v)>;
                if constexpr (std::is_same_v<T, std::int32_t>) {
                    out_ << std::to_string(v);
                } else if constexpr (std::is_same_v<T, double>) {
                    out_ << salus::format_number(v);
                    if (!inst.text.empty()) {
                        out_ << ' ' << inst.text;
                    }
                } else if constexpr (std::is_same_v<T, bool>) {
                    out_ << (v ? "true" : "false");
                } else if constexpr (std::is_same_v<T, std::string>) {
                    out_.write(v.data(), static_cast<std::streamsize>(v.size()));
                } else {
                    throw std::logic_error("mir::run: value cannot be printed");
                }
            },
            value);
        out_ << '\n';
    }

    const ArrayShape& array_shape(const Frame& frame, Index slot) const {
        const Type type = frame.function->slots.at(slot);
        if (type.kind != Type::Array) {
            throw std::logic_error("mir::run: expected an array slot");
        }
        return module_.arrays.at(type.shape);
    }

    void make_array(Frame& frame, const Instruction& inst) {
        const ArrayShape& shape = array_shape(frame, inst.dst);
        const bool repeat = inst.op == Op::RepeatArray;
        const auto operands = repeat ? std::size_t{1} : static_cast<std::size_t>(shape.length);
        if (inst.args.size() != operands) {
            throw std::logic_error("mir::run: array initializer count does not match its shape");
        }
        auto array = std::make_shared<ArrayValue>();
        if (shape.length > 0) {
            array->elements.reserve(operands);
            for (Index src : inst.args) {
                array->elements.push_back(slot(frame, src));
            }
        }
        store(frame, inst.dst, ArrayHandle(std::move(array)));
    }

    void index_array(Frame& frame, const Instruction& inst) {
        const auto& array = as<ArrayHandle>(arg(frame, inst, 0));
        const std::int32_t index = as<std::int32_t>(arg(frame, inst, 1));
        const auto& shape = array_shape(frame, inst.args[0]);
        if (index < 0 || index >= shape.length) {
            hit("panic.index", inst.pos);
            fail(inst.pos, "array index out of bounds");
        }
        const auto physical = array->elements.size() == 1 ? 0 : static_cast<std::size_t>(index);
        store(frame, inst.dst, array->elements.at(physical));
    }

    void guard(const Instruction& inst, const Frame& frame) {
        if (as<bool>(arg(frame, inst, 0))) {
            return;
        }
        const std::string& name = frame.function->name;
        if (inst.text == "pre") {
            hit("panic.pre", inst.pos);
            fail(inst.pos, "precondition failed in `" + name + "`");
        }
        if (inst.text == "post") {
            hit("panic.post", inst.pos);
            fail(inst.pos, "postcondition failed in `" + name + "`");
        }
        if (inst.text == "assert") {
            hit("panic.assert", inst.pos);
            fail(inst.pos, "assertion failed");
        }
        throw std::logic_error("mir::run: unknown guard kind " + inst.text);
    }

    // Returns true when execution of the whole program has finished.
    bool step(Value& final_result);
};

bool Machine::step(Value& final_result) {
    Frame& frame = frames_.back();
    const auto& code = frame.function->code;
    if (frame.pc >= code.size()) {
        throw std::logic_error("mir::run: control fell off the end of `" + frame.function->name + "`");
    }
    const Instruction& inst = code[frame.pc];
    Index next = frame.pc + 1;

    switch (inst.op) {
    case Op::Integer:
        store(frame, inst.dst, inst.integer);
        break;
    case Op::Float:
        if (!std::isfinite(inst.number)) {
            fail(inst.pos, "numeric overflow: the numeric literal is not a finite f64");
        }
        store(frame, inst.dst, inst.number);
        break;
    case Op::Boolean:
        store(frame, inst.dst, inst.integer != 0);
        break;
    case Op::String:
        store(frame, inst.dst, inst.text);
        break;
    case Op::Copy:
        store(frame, inst.dst, arg(frame, inst, 0));
        break;
    case Op::Bind:
        hit("mir.bind", inst.pos);
        store(frame, inst.dst, arg(frame, inst, 0));
        break;
    case Op::Unary:
        store(frame, inst.dst, unary(inst, arg(frame, inst, 0)));
        break;
    case Op::Binary:
        store(frame, inst.dst, binary(inst, arg(frame, inst, 0), arg(frame, inst, 1)));
        break;
    case Op::ToFloat:
        store(frame, inst.dst, static_cast<double>(as<std::int32_t>(arg(frame, inst, 0))));
        break;
    case Op::Scale: {
        const double r = as<double>(arg(frame, inst, 0)) * inst.number;
        if (!std::isfinite(r)) {
            fail(inst.pos, "numeric overflow: the unit conversion result is not a finite f64");
        }
        store(frame, inst.dst, r);
        break;
    }
    case Op::Protect:
        store(frame, inst.dst, Protected{as<std::string>(arg(frame, inst, 0))});
        break;
    case Op::MakeArray:
    case Op::RepeatArray:
        make_array(frame, inst);
        break;
    case Op::IndexArray:
        index_array(frame, inst);
        break;
    case Op::Call: {
        hit("mir.call", inst.pos);
        if (inst.target >= module_.functions.size()) {
            throw std::logic_error("mir::run: call target out of range");
        }
        const Function& callee = module_.functions[inst.target];
        if (frames_.size() >= static_cast<std::size_t>(call_limit)) {
            fail(inst.pos, "recursion limit of " + std::to_string(call_limit) +
                               " nested calls exceeded in `" + callee.name + "`");
        }
        if (inst.args.size() != callee.parameters || callee.parameters > callee.slots.size()) {
            throw std::logic_error("mir::run: call arity mismatch for `" + callee.name + "`");
        }
        std::vector<Value> arguments;
        arguments.reserve(inst.args.size());
        for (std::size_t i = 0; i < inst.args.size(); ++i) {
            arguments.push_back(arg(frame, inst, i));
        }
        frame.pc = next;
        const Index result_slot = inst.dst;
        push_frame(inst.target, result_slot); // Invalidates `frame`.
        Frame& callee_frame = frames_.back();
        for (std::size_t i = 0; i < arguments.size(); ++i) {
            callee_frame.slots[i] = std::move(arguments[i]);
        }
        return false;
    }
    case Op::Print:
        print(inst, arg(frame, inst, 0));
        break;
    case Op::Audit:
        out_.flush();
        audit_ << salus::audit_line(as<std::string>(arg(frame, inst, 0)));
        audit_.flush();
        break;
    case Op::Guard:
        guard(inst, frame);
        break;
    case Op::Branch:
        if (as<bool>(arg(frame, inst, 0))) {
            hit("mir.branch.true", inst.pos);
            next = inst.target;
        } else {
            hit("mir.branch.false", inst.pos);
            next = inst.otherwise;
        }
        break;
    case Op::Jump:
        next = inst.target;
        break;
    case Op::Return: {
        hit("mir.return", inst.pos);
        Value value = inst.args.empty() ? Value{} : arg(frame, inst, 0);
        const Index result_slot = frame.result_slot;
        frames_.pop_back(); // Invalidates `frame`.
        if (frames_.empty()) {
            final_result = std::move(value);
            return true;
        }
        store(frames_.back(), result_slot, std::move(value));
        return false;
    }
    }
    frame.pc = next;
    return false;
}

Value Machine::run() {
    if (module_.entry >= module_.functions.size()) {
        throw std::logic_error("mir::run: module has no entry function");
    }
    push_frame(module_.entry, none);
    Value result;
    while (!step(result)) {
    }
    return result;
}

} // namespace

void run(const Module& module, std::ostream& out, std::ostream& audit,
         std::ostream* hits, std::ostream* result) {
    Machine machine(module, out, audit, hits);
    const Value value = machine.run();
    out.flush();
    if (result != nullptr) {
        if (const auto* i = std::get_if<std::int32_t>(&value)) {
            *result << "result i32:" << *i << '\n';
        } else {
            *result << "result unit\n";
        }
        result->flush();
    }
}

} // namespace salus::mir
