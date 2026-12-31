#include "mir_repl.hpp"

#include "mir_vm_internal.hpp"
#include "mir_reload.hpp"

#include <utility>

namespace salus::mir {
namespace {

using namespace vm_detail;

std::string repl_unit_suffix(const detail::Type& raw) {
    const detail::Type& type = raw.referent();
    const auto& unit = type.kind == detail::Kind::RangeValue
        ? type.structure->bounded_range()->base.unit
        : type.unit;
    if (!unit.symbols.empty()) return unit_text(unit);
    return {};
}

std::string format_repl_result(const Module& module, const Value& value, Type mir_type,
                               const detail::Type& raw_type) {
    const detail::Type& t = raw_type.referent();
    using detail::Kind;
    switch (t.kind) {
    case Kind::Void:
        return {};
    case Kind::Secret:
        return "<secret>";
    case Kind::Text:
    case Kind::Phi:
    case Kind::PatientId:
    case Kind::LoincCode:
    case Kind::SnomedCode:
    case Kind::Kcd8Code:
    case Kind::Kcd9Code:
        return "<masked>";
    case Kind::Char:
        return salus::format_char_literal(std::get<std::uint32_t>(value));
    case Kind::JobPriority:
        return "task::Priority::" + std::string(job_priority_names.at(std::get<std::int32_t>(value)));
    case Kind::RoundingMode:
        return "RoundingMode::" + std::string(rounding_mode_names.at(std::get<std::int32_t>(value)));
    case Kind::Int8:
    case Kind::Int16:
    case Kind::Int32:
    case Kind::Int64:
    case Kind::UInt8:
    case Kind::UInt16:
    case Kind::UInt32:
    case Kind::UInt64:
    case Kind::USize:
    case Kind::RangeValue:
    case Kind::Number:
    case Kind::Float32:
    case Kind::Range:
    case Kind::Bool:
    case Kind::Point:
    case Kind::Affine: {
        std::string out;
        Machine::display(module, out, mir_type, repl_unit_suffix(raw_type), value);
        return out;
    }
    default:
        return "<" + detail::type_spelling(raw_type) + ">";
    }
}

coop::Routine<int> run_repl_root_task(
    MirTaskSession* session,
    const Module* origin,
    std::shared_ptr<const CodeRevision> revision,
    std::vector<Value> arguments,
    const std::vector<std::optional<std::size_t>>* input_cell_targets,
    Value* out_result,
    std::vector<Value>* out_bindings,
    std::vector<std::optional<std::size_t>>* out_cell_targets) {
    Machine machine(*origin, session->out, session->audit, session->hits,
                    session->debugger, session->before_input, {}, session);
    machine.set_mask_output(session->mask_output);
    machine.set_repl_outputs(out_bindings, out_cell_targets);
    struct ScopeGuard {
        Machine& machine;
        ~ScopeGuard() { machine.finish_task_scopes(); }
    } guard{machine};
    machine.push_root_frame(*origin, 0, std::move(revision));
    Frame& root = machine.back_frame();
    if (arguments.size() != root.function->parameters) {
        throw std::logic_error("mir::repl: parameter arity mismatch");
    }
    for (std::size_t i = 0; i < arguments.size(); ++i) {
        root.slots[i] = std::move(arguments[i]);
    }
    if (input_cell_targets) {
        for (std::size_t i = 0; i < input_cell_targets->size() && i < root.slots.size(); ++i) {
            if (const auto target = (*input_cell_targets)[i]; target && *target < root.slots.size()) {
                if (auto* rp = std::get_if<RawPtrValue>(&root.slots[i])) {
                    rp->cell = &root.slots[*target];
                }
            }
        }
    }
    co_await machine.run_frames_async(0);
    if (machine.cancellation()) throw coop::Cancelled{machine.cancellation()};
    if (out_result) *out_result = std::move(machine.final_result_ref());
    co_return 0;
}

} // namespace

struct MirReplInterpreter::State {
    Module sentinel_module;
    RunOptions options;
    std::ostream& out;
    std::ostream& audit;
    MirTaskSession session;
    std::vector<Value> bindings;
    std::vector<std::optional<std::size_t>> cell_ref_targets;
    std::vector<std::shared_ptr<const CodeRevision>> revisions;
    unsigned next_revision = 1;

    State(std::istream& in, std::ostream& out_stream, std::ostream& audit_stream)
        : options(make_options(in)),
          out(out_stream),
          audit(audit_stream),
          session(sentinel_module, options, {}, out_stream, audit_stream, nullptr, nullptr, nullptr) {
        session.mask_output = true;
    }

    static RunOptions make_options(std::istream& in) {
        RunOptions opts;
        opts.input = &in;
        return opts;
    }
};

MirReplInterpreter::MirReplInterpreter(std::istream& in, std::ostream& out, std::ostream& audit)
    : state_(std::make_unique<State>(in, out, audit)) {}

MirReplInterpreter::~MirReplInterpreter() = default;

void MirReplInterpreter::set_trace(bool enabled) {
    state_->session.scheduler.set_trace(enabled ? &state_->audit : nullptr);
}

void MirReplInterpreter::clear_values() {
    state_->bindings.clear();
    state_->cell_ref_targets.clear();
    state_->session.channels.clear();
    state_->session.groups.clear();
    state_->session.atomics.clear();
    state_->session.fast_cache.clear();
    state_->revisions.clear();
}

std::string MirReplInterpreter::run_cell(const Program& program, const detail::Analysis& analysis,
                                         const Statement& cell, const std::vector<Parameter>& params,
                                         const detail::Signature& signature,
                                         const detail::Type& result_type) {
    State& st = *state_;
    auto lowered = std::make_unique<Module>(lower_mir_repl_cell(program, cell, params, signature, cell.pos, analysis));
    const Module& mod_ref = *lowered;
    auto rev = std::make_shared<CodeRevision>(
        mod_ref, std::move(lowered), st.next_revision++, program, std::vector<std::string_view>{}, std::string{});
    st.revisions.push_back(rev);

    std::vector<Value> args = std::move(st.bindings);
    st.bindings.clear();
    const std::vector<std::optional<std::size_t>> in_targets = std::move(st.cell_ref_targets);
    st.cell_ref_targets.clear();

    Value final_result;
    std::vector<Value> next_bindings;
    std::vector<std::optional<std::size_t>> next_targets;
    try {
        st.session.scheduler.run(
            run_repl_root_task(&st.session, &rev->code, rev, std::move(args), &in_targets,
                               &final_result, &next_bindings, &next_targets),
            cell.pos, st.session.scheduler.now());
    } catch (const coop::Halt& halted) {
        clear_values();
        throw halted.diagnostic;
    } catch (const Diagnostic&) {
        clear_values();
        throw;
    }

    st.bindings = std::move(next_bindings);
    st.cell_ref_targets = std::move(next_targets);

    std::string formatted;
    if (cell.kind == Statement::Kind::Tail) {
        const Type mir_res = rev->code.functions.at(0).result;
        formatted = format_repl_result(rev->code, final_result, mir_res, result_type);
        if (!std::holds_alternative<std::monostate>(final_result)) {
            Machine cleanup_vm(rev->code, st.out, st.audit, nullptr, nullptr, nullptr, {}, &st.session);
            cleanup_vm.set_mask_output(true);
            try {
                cleanup_vm.drop_entry_value(std::move(final_result));
            } catch (const coop::Halt& halted) {
                clear_values();
                throw halted.diagnostic;
            } catch (const Diagnostic&) {
                try {
                    close_cell_scope();
                } catch (...) {
                    clear_values();
                    throw;
                }
                throw;
            }
        }
    }
    return formatted;
}

void MirReplInterpreter::close_cell_scope() {
    State& st = *state_;
    if (st.bindings.empty() && st.session.channels.empty()) {
        clear_values();
        return;
    }
    const Module& mod_ref = st.revisions.empty() ? st.sentinel_module : st.revisions.back()->code;
    Machine cleanup_vm(mod_ref, st.out, st.audit, nullptr, nullptr, nullptr, {}, &st.session);
    cleanup_vm.set_mask_output(true);
    std::vector<Value> pending = std::move(st.bindings);
    st.bindings.clear();
    st.cell_ref_targets.clear();
    try {
        cleanup_vm.drop_session_bindings(pending);
        cleanup_vm.drain_session_channels();
    } catch (const coop::Halt& halted) {
        clear_values();
        throw halted.diagnostic;
    } catch (const Diagnostic&) {
        clear_values();
        throw;
    }
    clear_values();
}

} // namespace salus::mir
