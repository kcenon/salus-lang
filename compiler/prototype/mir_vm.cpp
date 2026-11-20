#include "mir.hpp"
#include "mir_reload.hpp"

#include "i32.hpp"
#include "mir_breakpoints.hpp"
#include "scalar_io.hpp"
#include "units.hpp"
#include "spatial.hpp"
#include "task_runtime.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <iostream>
#include <memory>
#include <optional>
#include <ostream>
#include <sstream>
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

// The checked slot type carries the frame or the direction of the transform.
using Point = std::array<double, 3>;
struct Affine {};

struct ArrayValue;
using ArrayHandle = std::shared_ptr<const ArrayValue>;

// A mutable owned aggregate: a struct or an array reaching a struct. Owning
// slots hold the only owning handle; borrowed projections (fields, indexed
// elements, destructor self) hold extra shared handles that are never dropped.
struct Object;
using ObjectHandle = std::shared_ptr<Object>;

using Value = std::variant<std::monostate, std::int32_t, double, bool, std::string, Protected,
                           ArrayHandle, ObjectHandle, Point, Affine, I32Range>;

// Immutable copy array. A repeated array stores at most one physical element
// regardless of its logical length; a literal array stores every element.
struct ArrayValue {
    std::vector<Value> elements;
};

struct Object {
    std::shared_ptr<const CodeRevision> retained;
    const Module* origin; // Defines the shape and destructor indices of this value.
    Type type;
    Position created;            // MakeStruct position (or array creation position).
    std::vector<Value> children; // Struct fields in declaration order, or array elements.
    bool released = false;
};

struct Frame {
    const Module* image;
    const Function* function;
    unsigned revision;
    std::shared_ptr<const CodeRevision> retained;
    std::shared_ptr<int> async_lease;
    std::vector<Value> slots;
    Index pc = 0;
    Index result_slot = none; // Caller slot receiving the return value.
    std::uint64_t debug_id = 0; // Unique per invocation under a debugger.
    Index site = none;          // Most recent Site of this frame (debug lowering).
    Index debug_pc = none;      // Active instruction, including a suspended call or channel operation.
};

// A panic raised while already unwinding bypasses every further cleanup and,
// through the shared coop::Halt, halts every cooperative task immediately.
using Halt = coop::Halt;

constexpr int destructor_call_limit = call_limit + cleanup_call_reserve;

class Machine {
public:
    Machine(const Module& module, std::ostream& out, std::ostream& audit, std::ostream* hits,
            Debugger* debugger, std::shared_ptr<const CodeRevision> job_image = {})
        : module_(module), out_(out), audit_(audit), hits_(hits), debugger_(debugger),
          job_image_(std::move(job_image)) {}

    // Runs `function_index` as a fresh task root with the given arguments.
    Value run_task(Index function_index, std::vector<Value> arguments);

private:
    const Module& module_;
    std::ostream& out_;
    std::ostream& audit_;
    std::ostream* hits_;
    Debugger* debugger_;       // Null outside a debug session.
    std::shared_ptr<const CodeRevision> job_image_; // The revision checked at CPU job submission.
    std::uint64_t task_ = 0;   // Debug task id of this machine.
    std::deque<Frame> frames_; // Stable references across pushes.
    Value final_result_;
    int unwinding_ = 0;
    int in_destructor_ = 0;

    void hit(std::string_view event, Position pos) {
        if (hits_ == nullptr) {
            return;
        }
        out_.flush();
        *hits_ << "hit " << event << ' ' << pos.line << ':' << pos.column << '\n';
        hits_->flush();
    }

    [[noreturn]] void fail(const char* kind, Position pos, std::string message) {
        out_.flush();
        panic(kind, pos);
        throw Diagnostic{pos, "E_RUNTIME", std::move(message)};
    }

    [[noreturn]] void halt(const Diagnostic& secondary) {
        out_.flush();
        throw Halt{Diagnostic{secondary.pos, "E_RUNTIME",
                              "double panic while unwinding: " + secondary.message}};
    }

    void push_frame(const Module& origin, Index index, Index result_slot) {
        const Module* image = &origin;
        unsigned revision = 1;
        std::shared_ptr<int> lease;
        auto retained = job_image_;
        if (debugger_ && debugger_->live) {
            auto& live = *debugger_->live;
            const auto& name = origin.functions.at(index).name;
            if (!retained) {
                retained = live.image();
                lease = live.retain_async(name);
            }
            image = &retained->code;
            index = retained->functions.at(name);
            revision = retained->id;
        }
        const Function& fn = image->functions.at(index);
        frames_.push_back(Frame{image, &fn, revision, std::move(retained), std::move(lease), std::vector<Value>(fn.slots.size()),
                                0, result_slot, debugger_ ? debugger_->frame_started() : 0, none});
    }

    // -- Debugging -------------------------------------------------------------

    // Display text of a binding. Strings of every kind are masked here, before
    // any session can serialize them; aggregates and task handles are opaque.
    std::string render(const Frame& frame, const Binding& binding) const {
        if (binding.slot == none) return "()";
        const Type type = frame.function->slots.at(binding.slot);
        const Value& value = slot(frame, binding.slot);
        if (std::holds_alternative<std::monostate>(value)) {
            return frame.image->owns(type) ? "<moved>" : "<uninitialized>";
        }
        if (binding.type == "task::Priority")
            return "task::Priority::" + std::string(job_priority_names.at(std::get<std::int32_t>(value)));
        switch (type.kind) {
        case Type::Text:
        case Type::Phi:
        case Type::PatientId: return "<masked>";
        case Type::I32:
        case Type::Range:
        case Type::Bool:
        case Type::F64:
        case Type::PointLps:
        case Type::PointRas:
        case Type::AffineLpsRas:
        case Type::AffineRasLps: {
            std::string text;
            display(text, type, binding.unit, value);
            return text;
        }
        default: return "<opaque>";
        }
    }

    // Frames of this task, innermost first; a caller reports the site it is
    // suspended in. Only the innermost binding of each visible name is listed,
    // in declaration order.
    std::vector<DebugFrame> debug_stack(std::optional<Position> fault = std::nullopt) const {
        std::vector<DebugFrame> stack;
        for (auto frame = frames_.rbegin(); frame != frames_.rend(); ++frame) {
            const Function& fn = *frame->function;
            DebugFrame entry{frame->debug_id, fn.name, fn.pos, {}, frame->revision};
            Index scope = fn.parameters > 0 && fn.bindings.size() >= fn.parameters ? fn.parameters - 1 : none;
            if (fault && frame->debug_pc != none) {
                entry.pos = frame == frames_.rbegin() ? *fault : fn.code.at(frame->debug_pc).pos;
                scope = fn.debug_scopes.at(frame->debug_pc);
            } else if (frame->site != none) {
                entry.pos = fn.code.at(frame->site).pos;
                scope = fn.code.at(frame->site).target;
            }
            std::vector<const Binding*> visible;
            for (Index b = scope; b != none; b = fn.bindings.at(b).previous) {
                const Binding& binding = fn.bindings.at(b);
                bool shadowed = false;
                for (const Binding* inner : visible) shadowed = shadowed || inner->name == binding.name;
                if (!shadowed) visible.push_back(&binding);
            }
            for (auto it = visible.rbegin(); it != visible.rend(); ++it) {
                const auto& binding = **it;
                DebugLocal local{binding.name, binding.type, render(*frame, binding)};
                if (binding.slot != none && fn.slots.at(binding.slot) == Type::Atomic) {
                    if (auto cell = std::get_if<std::int32_t>(&slot(*frame, binding.slot))) local.atomic = *cell;
                }
                entry.locals.push_back(std::move(local));
            }
            stack.push_back(std::move(entry));
        }
        return stack;
    }

    void panic(const char* kind, Position pos) {
        if (!debugger_) return;
        out_.flush();
        const DebugSite at{task_, frames_.back().debug_id, frames_.size(), pos, false, nullptr, frames_.back().revision};
        debugger_->panic(at, kind, unwinding_ > 0, [this, pos] { return debug_stack(pos); });
    }

    bool test_condition(const Frame& frame, const DebugPredicate& predicate) const {
        std::vector<Value> arguments;
        for (Index index : predicate.inputs) {
            const Value& value = slot(frame, index);
            if (!std::holds_alternative<std::int32_t>(value) && !std::holds_alternative<double>(value) &&
                !std::holds_alternative<bool>(value)) throw Diagnostic{{}, "E_DEBUG", "scalar unavailable"};
            arguments.push_back(value);
        }
        std::ostringstream sink;
        Machine isolated(predicate.code, sink, sink, nullptr, nullptr);
        return std::get<bool>(isolated.run_task(predicate.code.entry, std::move(arguments)));
    }

    void site(Frame& frame, const Instruction& inst) {
        const Position previous = frame.site == none ? Position{0, 0} : frame.function->code.at(frame.site).pos;
        frame.site = frame.pc;
        if (!debugger_) return;
        out_.flush(); // Program output so far precedes the stop.
        const bool entry = previous.line != inst.pos.line || inst.pos.column <= previous.column;
        debugger_->site({task_, frame.debug_id, frames_.size(), inst.pos, entry, &inst, frame.revision},
                        [this] { return debug_stack(); },
                        [&](const DebugPredicate& predicate) { return test_condition(frame, predicate); });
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

    // -- Ownership: moving and clearing -------------------------------------

    bool move_only(const Frame& frame, Index index) const {
        return frame.image->owns(frame.function->slots.at(index));
    }

    // Moves a value out of a slot, leaving it empty.
    static Value take(Frame& frame, Index index) {
        if (index >= frame.slots.size()) {
            throw std::logic_error("mir::run: slot index out of range");
        }
        return std::exchange(frame.slots[index], Value{});
    }

    // Moves a move-only value, copies anything else.
    Value transfer(Frame& frame, Index index) {
        if (move_only(frame, index)) {
            return take(frame, index);
        }
        return slot(frame, index);
    }

    // Runs each cleanup step once, in order. The first panic outside an
    // existing unwind becomes primary; the remaining steps then run under
    // unwind and the primary panic propagates. A panic during unwind halts.
    template <class StepFn>
    void cleanup(std::size_t count, StepFn&& fn) {
        std::optional<Diagnostic> primary;
        for (std::size_t i = 0; i < count; ++i) {
            try {
                fn(i);
            } catch (const Diagnostic& d) {
                if (unwinding_ > 0) {
                    halt(d);
                }
                primary = d;
                ++unwinding_;
            }
        }
        if (primary) {
            --unwinding_;
            throw *primary;
        }
    }

    void drop_value(Value value) {
        if (auto* object = std::get_if<ObjectHandle>(&value)) {
            release(*object);
        }
        // Null, scalars and immutable copy arrays need no destruction.
    }

    // A struct runs its destructor with a borrowed self, then releases its
    // children in reverse declaration order; arrays release in reverse index.
    void release(const ObjectHandle& object) {
        if (!object || object->released) {
            return;
        }
        object->released = true;
        Index destructor = none;
        if (object->type.kind == Type::Struct) {
            destructor = object->origin->structures.at(object->type.shape).destructor;
        }
        const std::size_t n = object->children.size();
        cleanup(n + 1, [&](std::size_t i) {
            if (i == 0) {
                if (destructor != none) {
                    invoke_destructor(destructor, object);
                }
                return;
            }
            Value child = std::exchange(object->children[n - i], Value{});
            drop_value(std::move(child));
        });
    }

    struct Counter {
        int& count;
        explicit Counter(int& c) : count(c) { ++count; }
        ~Counter() { --count; }
        Counter(const Counter&) = delete;
        Counter& operator=(const Counter&) = delete;
    };

    // Synchronously runs the lowered destructor frame on a borrowed self.
    void invoke_destructor(Index function_index, const ObjectHandle& self) {
        const Function& fn = self->origin->functions.at(function_index);
        hit(unwinding_ > 0 ? "mir.drop.unwind" : "mir.drop.normal", self->created);
        if (frames_.size() >= static_cast<std::size_t>(destructor_call_limit)) {
            fail("recursion", fn.pos, "recursion limit of " + std::to_string(destructor_call_limit) +
                             " nested calls exceeded in `" + fn.name + "`");
        }
        if (fn.parameters < 1 || fn.slots.empty()) {
            throw std::logic_error("mir::run: destructor `" + fn.name + "` lacks a self parameter");
        }
        const std::size_t base = frames_.size();
        const Counter active(in_destructor_);
        coop::detail::SyncRegion synchronous;
        push_frame(*self->origin, function_index, none);
        frames_.back().slots[0] = ObjectHandle(self); // Borrowed: never in owners.
        run_frames(base);
    }

    // Drops every live owning slot of the frames above `base`, newest frame
    // first, each in reverse allocation order with the protected result last.
    void unwind_frames(std::size_t base) {
        const Counter unwinding(unwinding_);
        while (frames_.size() > base) {
            Frame& frame = frames_.back();
            const Function& fn = *frame.function;
            try {
                for (auto it = fn.owners.rbegin(); it != fn.owners.rend(); ++it) {
                    if (*it != fn.protected_result) drop_value(take(frame, *it));
                }
                if (fn.protected_result != none) drop_value(take(frame, fn.protected_result));
            } catch (const Diagnostic& secondary) {
                halt(secondary);
            }
            frames_.pop_back();
        }
    }

    void run_frames(std::size_t base) {
        while (frames_.size() > base) {
            try {
                step();
            } catch (const Diagnostic& d) {
                if (unwinding_ > 0) {
                    halt(d);
                }
                unwind_frames(base);
                throw;
            }
        }
    }

    // -- Scalars -------------------------------------------------------------

    std::int32_t checked_i32(char op, std::int32_t left, std::int32_t right, Position pos) {
        try {
            return salus::eval_i32(op, left, right, pos);
        } catch (const Diagnostic&) {
            const bool zero = op == '/' && right == 0;
            hit(zero ? "panic.integer-div-zero" : "panic.integer-overflow", pos);
            out_.flush();
            panic(zero ? "division" : "overflow", pos);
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
                    fail("division", inst.pos, "division by zero");
                }
                r = a / b;
                break;
            }
            if (!std::isfinite(r)) {
                fail("overflow", inst.pos, "numeric overflow: the result of `" + op + "` is not a finite f64");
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

    // The single scalar display used by Print and Format. The checked slot
    // type selects the rendering; protected bytes, aggregates, handles and
    // unit values are never rendered. Text bytes are appended verbatim.
    static void display(std::string& text, Type type, std::string_view unit, const Value& value) {
        if (!unit.empty() && type != Type::F64) throw std::logic_error("mir::run: unit suffix on non-f64 display");
        switch (type.kind) {
        case Type::I32: text += std::to_string(as<std::int32_t>(value)); return;
        case Type::Range: text += as<I32Range>(value).text(); return;
        case Type::Bool: text += as<bool>(value) ? "true" : "false"; return;
        case Type::Text: text += as<std::string>(value); return;
        case Type::F64:
            text += salus::format_number(as<double>(value));
            if (!unit.empty()) {
                text += ' ';
                text += unit;
            }
            return;
        case Type::PointRas:
        case Type::PointLps:
            text += salus::format_point(spatial_label(type), as<Point>(value));
            return;
        case Type::AffineRasLps:
        case Type::AffineLpsRas:
            (void)as<Affine>(value);
            text += spatial_label(type);
            return;
        default: throw std::logic_error("mir::run: value cannot be displayed");
        }
    }

    void print(const Frame& frame, const Instruction& inst, const Value& value) {
        std::string line;
        display(line, frame.function->slots.at(inst.args.at(0)), inst.text, value);
        out_ << line << '\n';
    }

    void format(Frame& frame, const Instruction& inst) {
        if (inst.format_units.size() != inst.args.size()) {
            throw std::logic_error("mir::run: format units do not match its operands");
        }
        std::string text;
        for (std::size_t i = 0; i < inst.args.size(); ++i) {
            display(text, frame.function->slots.at(inst.args[i]), inst.format_units[i], arg(frame, inst, i));
        }
        store(frame, inst.dst, std::move(text));
    }

    // -- Aggregates ------------------------------------------------------------

    const ArrayShape& array_shape(const Frame& frame, Index slot) const {
        const Type type = frame.function->slots.at(slot);
        if (type.kind != Type::Array) {
            throw std::logic_error("mir::run: expected an array slot");
        }
        return frame.image->arrays.at(type.shape);
    }

    void make_object(Frame& frame, const Instruction& inst, std::size_t count) {
        auto object = std::make_shared<Object>();
        object->origin = frame.image;
        object->retained = frame.retained;
        object->type = frame.function->slots.at(inst.dst);
        object->created = inst.pos;
        object->children.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            object->children.push_back(transfer(frame, inst.args[i]));
        }
        store(frame, inst.dst, std::move(object));
    }

    void make_array(Frame& frame, const Instruction& inst) {
        const ArrayShape& shape = array_shape(frame, inst.dst);
        const bool repeat = inst.op == Op::RepeatArray;
        const auto operands = repeat ? std::size_t{1} : static_cast<std::size_t>(shape.length);
        if (inst.args.size() != operands) {
            throw std::logic_error("mir::run: array initializer count does not match its shape");
        }
        const Type type = frame.function->slots.at(inst.dst);
        if (frame.image->owns(type)) {
            if (repeat && shape.length > 1) {
                throw std::logic_error("mir::run: repeat of a move-only value");
            }
            // A zero-length repeat leaves its initializer for statement cleanup.
            make_object(frame, inst, shape.length == 0 ? 0 : operands);
            return;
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
        const Value& receiver = arg(frame, inst, 0);
        const std::int32_t index = as<std::int32_t>(arg(frame, inst, 1));
        const auto& shape = array_shape(frame, inst.args[0]);
        if (index < 0 || index >= shape.length) {
            hit("panic.index", inst.pos);
            fail("bounds", inst.pos, "array index out of bounds");
        }
        if (const auto* object = std::get_if<ObjectHandle>(&receiver)) {
            auto& cell = (*object)->children.at(static_cast<std::size_t>(index));
            Value element = inst.op == Op::TakeElement ? std::exchange(cell, Value{}) : cell;
            store(frame, inst.dst, std::move(element));
            return;
        }
        if (inst.op == Op::TakeElement) throw std::logic_error("mir::run: taking a Copy array element");
        const auto& array = as<ArrayHandle>(receiver);
        const auto physical = array->elements.size() == 1 ? 0 : static_cast<std::size_t>(index);
        Value element = array->elements.at(physical);
        store(frame, inst.dst, std::move(element));
    }

    void make_struct(Frame& frame, const Instruction& inst) {
        const Type type = frame.function->slots.at(inst.dst);
        if (type.kind != Type::Struct) {
            throw std::logic_error("mir::run: expected a struct slot");
        }
        const StructShape& shape = frame.image->structures.at(type.shape);
        const auto& fields = shape.layout(inst.integer);
        if (inst.args.size() != fields.size()) {
            throw std::logic_error("mir::run: struct initializer count does not match its shape");
        }
        make_object(frame, inst, fields.size());
    }

    Object& struct_operand(const Frame& frame, const Instruction& inst) {
        const auto& object = as<ObjectHandle>(arg(frame, inst, 0));
        if (!object || object->type.kind != Type::Struct) {
            throw std::logic_error("mir::run: field access on a non-struct value");
        }
        if (inst.target >= object->children.size()) {
            throw std::logic_error("mir::run: field index out of range");
        }
        return *object;
    }

    void field(Frame& frame, const Instruction& inst) {
        Object& object = struct_operand(frame, inst);
        // Move-only fields are borrowed (shared handle); copy fields are copied.
        Value value = object.children[inst.target];
        store(frame, inst.dst, std::move(value));
    }

    void take_field(Frame& frame, const Instruction& inst) {
        Object& object = struct_operand(frame, inst);
        Value value = std::exchange(object.children[inst.target], Value{});
        store(frame, inst.dst, std::move(value));
    }

    void guard(const Instruction& inst, const Frame& frame) {
        if (as<bool>(arg(frame, inst, 0))) {
            return;
        }
        const std::string& name = frame.function->name;
        if (inst.text == "pre") {
            hit("panic.pre", inst.pos);
            fail("pre", inst.pos, "precondition failed in `" + name + "`");
        }
        if (inst.text == "post") {
            hit("panic.post", inst.pos);
            fail("post", inst.pos, "postcondition failed in `" + name + "`");
        }
        if (inst.text == "assert") {
            hit("panic.assert", inst.pos);
            fail("assert", inst.pos, "assertion failed");
        }
        throw std::logic_error("mir::run: unknown guard kind " + inst.text);
    }

    // -- Tasks ---------------------------------------------------------------

    // Captures the child's arguments eagerly, left to right, then hands a
    // fresh task Machine to the scheduler. The child body references only
    // whole-run objects (module and streams), never this Machine or frame.
    void spawn(Frame& frame, const Instruction& inst) {
        if (inst.args.empty()) {
            throw std::logic_error("mir::run: spawn lacks a scope operand");
        }
        if (inst.target >= frame.image->functions.size()) {
            throw std::logic_error("mir::run: spawn target out of range");
        }
        const Function& callee = frame.image->functions[inst.target];
        const bool job = inst.op == Op::SpawnJob;
        if (inst.args.size() != 1 + callee.parameters + job || callee.parameters > callee.slots.size()) {
            throw std::logic_error("mir::run: spawn arity mismatch for `" + callee.name + "`");
        }
        const std::int32_t scope = as<std::int32_t>(arg(frame, inst, 0));
        std::vector<Value> captured;
        captured.reserve(callee.parameters);
        for (std::size_t i = 1; i <= callee.parameters; ++i) {
            captured.push_back(transfer(frame, inst.args[i]));
        }
        const Module& module = *frame.image;
        auto lease = debugger_ && debugger_->live ? debugger_->live->retain_async(callee.name) : nullptr;
        std::ostream& out = out_;
        std::ostream& audit = audit_;
        std::ostream* hits = hits_;
        Debugger* debugger = debugger_;
        const Index target = inst.target;
        auto body = [&module, &out, &audit, hits, debugger, target, job, retained = frame.retained,
                     lease = std::move(lease), arguments = std::move(captured)]() mutable {
            (void)lease; // A submitted future stays live until completion or cancellation.
            Machine child(module, out, audit, hits, debugger, job ? retained : nullptr);
            Value result = child.run_task(target, std::move(arguments));
            return job ? std::get<std::int32_t>(result) : 0;
        };
        if (job) {
            const auto priority = as<std::int32_t>(arg(frame, inst, inst.args.size() - 1));
            coop::StackTasks::spawn_job(scope, std::move(body), inst.pos, static_cast<JobPriority>(priority));
        } else coop::StackTasks::spawn(scope, std::move(body), inst.pos);
    }

    void step();
};

void Machine::step() {
    Frame& frame = frames_.back();
    const auto& code = frame.function->code;
    if (frame.pc >= code.size()) {
        throw std::logic_error("mir::run: control fell off the end of `" + frame.function->name + "`");
    }
    const Instruction& inst = code[frame.pc];
    if (debugger_) frame.debug_pc = frame.pc;
    Index next = frame.pc + 1;

    switch (inst.op) {
    case Op::Integer:
        store(frame, inst.dst, inst.integer);
        break;
    case Op::Float:
        if (!std::isfinite(inst.number)) {
            fail("overflow", inst.pos, "numeric overflow: the numeric literal is not a finite f64");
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
    case Op::Bind:
        if (inst.op == Op::Bind) hit("mir.bind", inst.pos);
        store(frame, inst.dst, transfer(frame, inst.args.at(0)));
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
        // Same separately rounded multiply-then-add as the AST interpreter.
        const double r = convert_unit_value(as<double>(arg(frame, inst, 0)), inst.number, inst.offset);
        if (!std::isfinite(r)) {
            fail("overflow", inst.pos, "numeric overflow: the unit conversion result is not a finite f64");
        }
        store(frame, inst.dst, r);
        break;
    }
    case Op::Protect:
        store(frame, inst.dst, Protected{as<std::string>(arg(frame, inst, 0))});
        break;
    case Op::MakeRange:
        store(frame, inst.dst, I32Range::bounded(as<std::int32_t>(arg(frame, inst, 0)),
                                                 as<std::int32_t>(arg(frame, inst, 1)), inst.integer != 0));
        break;
    case Op::RangeHasNext: {
        const auto& range = as<I32Range>(arg(frame, inst, 0));
        store(frame, inst.dst, range.first < range.past);
        break;
    }
    case Op::RangeTake: {
        auto& cursor = std::get<I32Range>(frame.slots.at(inst.args.at(0)));
        store(frame, inst.dst, static_cast<std::int32_t>(cursor.first++));
        break;
    }
    case Op::MakeArray:
    case Op::RepeatArray:
        make_array(frame, inst);
        break;
    case Op::IndexArray: case Op::TakeElement:
        index_array(frame, inst);
        break;
    case Op::MakeStruct:
        make_struct(frame, inst);
        break;
    case Op::Field:
        field(frame, inst);
        break;
    case Op::TakeField:
        take_field(frame, inst);
        break;
    case Op::Drop:
        // Clear each slot immediately before dropping its value.
        cleanup(inst.args.size(), [&](std::size_t i) { drop_value(take(frame, inst.args[i])); });
        break;
    case Op::ChannelNew: {
        const std::int32_t capacity = as<std::int32_t>(arg(frame, inst, 0));
        store(frame, inst.dst, coop::StackTasks::channel(capacity, inst.pos));
        break;
    }
    case Op::Send: {
        const std::int32_t channel = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t value = as<std::int32_t>(arg(frame, inst, 1));
        coop::StackTasks::send(channel, value, inst.pos);
        break;
    }
    case Op::Receive: {
        const std::int32_t channel = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t value = coop::StackTasks::receive(channel, inst.pos);
        store(frame, inst.dst, value);
        break;
    }
    case Op::ScopeOpen:
        store(frame, inst.dst, coop::StackTasks::open(inst.pos));
        break;
    case Op::TimedOpen: {
        const std::int32_t deadline = as<std::int32_t>(arg(frame, inst, 0));
        store(frame, inst.dst, coop::StackTasks::timed_open(deadline, inst.pos));
        break;
    }
    case Op::ScopeJoin:
        coop::StackTasks::join(as<std::int32_t>(arg(frame, inst, 0)), inst.pos);
        break;
    case Op::NextJob:
        store(frame, inst.dst, coop::StackTasks::next_job(as<std::int32_t>(arg(frame, inst, 0)), inst.pos));
        break;
    case Op::ScopeClose: {
        const bool completed = coop::StackTasks::close(as<std::int32_t>(arg(frame, inst, 0)), inst.pos);
        store(frame, inst.dst, completed);
        break;
    }
    case Op::ClockNow:
        store(frame, inst.dst, coop::StackTasks::now());
        break;
    case Op::SleepUntil:
        coop::StackTasks::sleep_until(as<std::int32_t>(arg(frame, inst, 0)), inst.pos);
        break;
    case Op::AtomicNew: {
        const std::int32_t initial = as<std::int32_t>(arg(frame, inst, 0));
        store(frame, inst.dst, coop::StackTasks::atomic(initial, inst.pos));
        break;
    }
    case Op::AtomicLoad: {
        const std::int32_t cell = as<std::int32_t>(arg(frame, inst, 0));
        store(frame, inst.dst, coop::StackTasks::load(cell, inst.pos));
        break;
    }
    case Op::AtomicStore: {
        const std::int32_t cell = as<std::int32_t>(arg(frame, inst, 0));
        const std::int32_t value = as<std::int32_t>(arg(frame, inst, 1));
        std::optional<std::int32_t> previous;
        coop::StackTasks::store(cell, value, inst.pos, debugger_ ? &previous : nullptr);
        if (previous && *previous != value) {
            const DebugSite at{task_, frame.debug_id, frames_.size(), inst.pos, false, &inst, frame.revision};
            debugger_->data_change(at, cell, *previous, value, [this, &inst] { return debug_stack(inst.pos); });
        }
        break;
    }
    case Op::JumpExpired:
        if (coop::StackTasks::expired(as<std::int32_t>(arg(frame, inst, 0)))) {
            next = inst.target;
        }
        break;
    case Op::JumpCancelled:
        if (coop::StackTasks::cancelled()) {
            next = inst.target;
        }
        break;
    case Op::Spawn: case Op::SpawnJob:
        spawn(frame, inst);
        break;
    case Op::Call: {
        hit("mir.call", inst.pos);
        if (inst.target >= frame.image->functions.size()) {
            throw std::logic_error("mir::run: call target out of range");
        }
        const Function& callee = frame.image->functions[inst.target];
        const int limit = in_destructor_ > 0 ? destructor_call_limit : call_limit;
        if (frames_.size() >= static_cast<std::size_t>(limit)) {
            fail("recursion", inst.pos, "recursion limit of " + std::to_string(limit) +
                               " nested calls exceeded in `" + callee.name + "`");
        }
        if (inst.args.size() != callee.parameters || callee.parameters > callee.slots.size()) {
            throw std::logic_error("mir::run: call arity mismatch for `" + callee.name + "`");
        }
        std::vector<Value> arguments;
        arguments.reserve(inst.args.size());
        for (std::size_t i = 0; i < inst.args.size(); ++i) {
            arguments.push_back(transfer(frame, inst.args[i]));
        }
        frame.pc = next;
        push_frame(*frame.image, inst.target, inst.dst);
        Frame& callee_frame = frames_.back();
        for (std::size_t i = 0; i < arguments.size(); ++i) {
            callee_frame.slots[i] = std::move(arguments[i]);
        }
        return;
    }
    case Op::Print:
        print(frame, inst, arg(frame, inst, 0));
        break;
    case Op::Format:
        format(frame, inst);
        break;
    case Op::MakePoint: {
        if (inst.args.size() != 3) {
            throw std::logic_error("mir::run: make_point expects three operands");
        }
        Point p{as<double>(arg(frame, inst, 0)), as<double>(arg(frame, inst, 1)),
                as<double>(arg(frame, inst, 2))};
        store(frame, inst.dst, p);
        break;
    }
    case Op::AffineFlip:
        store(frame, inst.dst, Affine{});
        break;
    case Op::ApplyAffine: {
        hit("mir.arithmetic", inst.pos);
        (void)as<Affine>(arg(frame, inst, 0));
        const Point& p = as<Point>(arg(frame, inst, 1));
        Point r{-p[0], -p[1], p[2]};
        store(frame, inst.dst, r);
        break;
    }
    case Op::Distance: {
        hit("mir.arithmetic", inst.pos);
        const Point& a = as<Point>(arg(frame, inst, 0));
        const Point& b = as<Point>(arg(frame, inst, 1));
        const double d = salus_hypot3(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
        if (!std::isfinite(d)) {
            fail("overflow", inst.pos, "numeric overflow: the distance is not a finite f64");
        }
        store(frame, inst.dst, d);
        break;
    }
    case Op::Audit:
        out_.flush();
        audit_ << salus::audit_line(as<std::string>(arg(frame, inst, 0)));
        audit_.flush();
        break;
    case Op::ReadLine: {
        out_.flush(); // Make prompts visible before blocking.
        std::string line;
        if (!salus::read_text_line(coop::StackTasks::input(), line)) {
            fail("input", inst.pos, "cannot read a UTF-8 input line");
        }
        store(frame, inst.dst, std::move(line));
        break;
    }
    case Op::TextField: {
        // Copy the view into an owned string before storing over any slot.
        std::string field(salus::text_field(as<std::string>(arg(frame, inst, 0)),
                                            as<std::string>(arg(frame, inst, 1)),
                                            as<std::int32_t>(arg(frame, inst, 2))));
        store(frame, inst.dst, std::move(field));
        break;
    }
    case Op::TextFieldCount: {
        const std::int32_t count = salus::text_field_count(as<std::string>(arg(frame, inst, 0)),
                                                           as<std::string>(arg(frame, inst, 1)));
        store(frame, inst.dst, count);
        break;
    }
    case Op::TextByteLen: {
        const std::int32_t length = salus::text_byte_len(as<std::string>(arg(frame, inst, 0)));
        store(frame, inst.dst, length);
        break;
    }
    case Op::TextContainsOnly: {
        const bool only = salus::text_contains_only(as<std::string>(arg(frame, inst, 0)),
                                                    as<std::string>(arg(frame, inst, 1)));
        store(frame, inst.dst, only);
        break;
    }
    case Op::Guard:
        guard(inst, frame);
        break;
    case Op::Site:
        site(frame, inst);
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
    case Op::Unreachable:
        throw std::logic_error("entered an unreachable MIR instruction");
    case Op::CancelReturn:
    case Op::Return: {
        // A cancelled call carries an empty result. Its caller tests the token
        // before reading that slot; normal owned results transfer to the caller.
        if (inst.op == Op::Return) hit("mir.return", inst.pos);
        Value value = inst.args.empty() ? Value{} : transfer(frame, inst.args[0]);
        const Index result_slot = frame.result_slot;
        frames_.pop_back(); // Invalidates `frame`.
        if (frames_.empty()) {
            final_result_ = std::move(value);
            return;
        }
        store(frames_.back(), result_slot, std::move(value));
        return;
    }
    }
    frame.pc = next;
}

Value Machine::run_task(Index function_index, std::vector<Value> arguments) {
    // A debugged task reports its end however it leaves: return, panic or cancellation.
    struct Finish {
        Debugger* debugger;
        std::uint64_t task;
        ~Finish() {
            if (debugger) debugger->task_finished(task);
        }
    };
    if (debugger_) {
        task_ = debugger_->task_started();
        if (module_.tasks || debugger_->live) coop::StackTasks::observe_panics([this](const char* kind, Position pos) {
            panic(kind, pos); // This worker is parked while the coordinator inspects its frames.
        });
    }
    const Finish finish{debugger_, task_};
    push_frame(module_, function_index, none);
    Frame& root = frames_.back();
    if (arguments.size() != root.function->parameters) {
        throw std::logic_error("mir::run: task arity mismatch for `" + root.function->name + "`");
    }
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        root.slots[i] = std::move(arguments[i]);
    }
    run_frames(0);
    return std::move(final_result_);
}

} // namespace

std::optional<int> run(const Module& module, std::ostream& out, std::ostream& audit,
         std::ostream* hits, const RunOptions& options, Debugger* debugger) {
    const auto& entry = module.functions.at(module.entry);
    auto main = [&] {
        Machine machine(module, out, audit, hits, debugger);
        Value value = machine.run_task(module.entry, {});
        if (entry.result != Type::I32 || coop::StackTasks::cancelled()) return 0;
        return std::get<std::int32_t>(value);
    };
    int value;
    try {
        if (module.tasks || options.choices || options.input || (debugger && debugger->live)) {
            coop::TaskHit observe;
            if (hits) observe = [&](const char* name, Position pos) {
                out.flush();
                *hits << "hit " << name << ' ' << pos.line << ':' << pos.column << '\n';
                hits->flush();
            };
            value = coop::StackTasks::run(options, std::move(observe), entry.pos, main);
        } else {
            value = main();
        }
    } catch (const coop::Halt& halted) {
        throw halted.diagnostic;
    }
    out.flush();
    if (options.result_trace) {
        if (entry.result == Type::I32) *options.result_trace << "result i32:" << value << '\n';
        else *options.result_trace << "result unit\n";
        options.result_trace->flush();
    }
    return entry.result == Type::I32 ? std::optional{value} : std::nullopt;
}

} // namespace salus::mir
