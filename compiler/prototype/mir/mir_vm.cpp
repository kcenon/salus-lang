#include "mir_vm_internal.hpp"

namespace salus::mir {
namespace vm_detail {

Object::~Object() {
    if (children.empty() && !arc && !sync_resource) return;
    thread_local bool draining = false;
    thread_local std::vector<ObjectHandle> work;
    thread_local std::vector<ArrayHandle> arr_work;
    auto enqueue_value = [&](Value& v) {
        if (auto* obj = std::get_if<ObjectHandle>(&v)) {
            if (*obj) work.push_back(std::move(*obj));
        } else if (auto* sl = std::get_if<SliceValue>(&v)) {
            if (sl->object) work.push_back(std::move(sl->object));
            if (sl->array) arr_work.push_back(std::move(sl->array));
            sl->single_cell = nullptr;
        } else if (auto* arr = std::get_if<ArrayHandle>(&v)) {
            if (*arr) arr_work.push_back(std::move(*arr));
        }
    };
    auto drain_fields = [&](Object& obj) {
        std::vector<Value> fields = std::move(obj.children);
        obj.children.clear();
        for (auto it = fields.rbegin(); it != fields.rend(); ++it) enqueue_value(*it);
        if (auto res = std::move(obj.sync_resource)) {
            if (auto* vm_res = dynamic_cast<VmSyncResource*>(res.get())) {
                Value dead_payload;
                if (vm_res->take_on_drop(std::uncaught_exceptions() > 0, dead_payload)) {
                    enqueue_value(dead_payload);
                }
            }
        }
        if (auto a = std::move(obj.arc)) {
            if (a->release() && a->box) work.push_back(std::move(a->box));
        }
    };
    drain_fields(*this);
    if (draining) return;
    draining = true;
    struct ResetGuard {
        bool& flag;
        ~ResetGuard() { flag = false; }
    } reset{draining};
    while (!work.empty() || !arr_work.empty()) {
        if (!work.empty()) {
            ObjectHandle cur = std::move(work.back());
            work.pop_back();
            if (cur && cur.use_count() == 1) drain_fields(*cur);
        } else {
            ArrayHandle cur_arr = std::move(arr_work.back());
            arr_work.pop_back();
            if (cur_arr && cur_arr.use_count() == 1) {
                std::vector<Value> els = std::move(cur_arr->elements);
                cur_arr->elements.clear();
                for (auto it = els.rbegin(); it != els.rend(); ++it) enqueue_value(*it);
            }
        }
    }
}

// 이미 되감기 중에 발생한 패닉은 이후의 모든 정리를 건너뛰고,
// 공유 coop::Halt를 통해 모든 협조적 태스크를 즉시 정지시킨다.

// 일반 출력을 먼저 flush해 히트 로그와 출력의 순서를 맞춘다. 로컬 모듈을 연결한 모듈(sources가 있음)은
// 모든 적중을 파일 번호와 진단 경로가 있는 JSON 줄로 쓰고, 단일 파일 모듈은 이전 형식을 그대로 쓴다.
void write_hit(const Module& module, std::ostream& out, std::ostream& hits, std::string_view point, Position pos) {
    out.flush();
    if (module.sources.empty()) {
        hits << legacy_hit_line(point, pos.line, pos.column);
    } else {
        const std::uint32_t file = pos.file < module.sources.size() ? pos.file : 0;
        hits << linked_hit_line(point, file, module.sources[file], pos.line, pos.column);
    }
    hits.flush();
}


void Machine::finish_task_scopes() {
    unwind_scopes_to(0);
}

void Machine::unwind_scopes_to(std::size_t target_depth) {
    if (!session_) return;
    while (opened_scopes_.size() > target_depth) {
        const std::int32_t id = opened_scopes_.back();
        opened_scopes_.pop_back();
        auto git = session_->groups.find(id);
        if (git != session_->groups.end()) {
            session_->scheduler.leave_scope(git->second);
            session_->groups.erase(git);
        }
    }
}

const std::shared_ptr<coop::Group>& Machine::cancellation() const noexcept { return cancellation_; }

void Machine::push_root_frame(const Module& origin, Index index, std::shared_ptr<const CodeRevision> local_image) {
    push_frame(origin, index, none, std::move(local_image));
}

Frame& Machine::back_frame() { return frames_.back(); }

Value& Machine::final_result_ref() { return final_result_; }

void Machine::start_debug_task(const std::function<void()>& register_panic) {
    if (!debugger_) return;
    task_ = debugger_->task_started();
    register_panic();
}

void Machine::finish_debug_task() const noexcept {
    if (debugger_) debugger_->task_finished(task_);
}

void Machine::debug_panic(const char* kind, Position pos) { panic(kind, pos); }

void Machine::drop_entry_value(Value v) { drop_value(std::move(v)); }

void Machine::drop_session_bindings(std::vector<Value>& values) {
    cleanup(values.size(), [&](std::size_t idx) {
        const std::size_t rev = values.size() - 1 - idx;
        drop_value(std::exchange(values[rev], Value{}));
    });
    values.clear();
}

void Machine::capture_repl_outputs(Frame& frame) {
    if (!repl_outputs_) return;
    const auto& out_slots = frame.image->repl_binding_outputs;
    repl_outputs_->clear();
    repl_outputs_->reserve(out_slots.size());
    if (repl_cell_ref_targets_) {
        repl_cell_ref_targets_->assign(out_slots.size(), std::nullopt);
        for (std::size_t i = 0; i < out_slots.size(); ++i) {
            const Index sidx = out_slots[i];
            if (frame.function->slots.at(sidx) != Type::CellRef) continue;
            if (const auto* rp = std::get_if<RawPtrValue>(&frame.slots.at(sidx)); rp && rp->cell) {
                for (std::size_t j = 0; j < out_slots.size(); ++j) {
                    if (rp->cell == &frame.slots.at(out_slots[j])) {
                        (*repl_cell_ref_targets_)[i] = j;
                        break;
                    }
                }
            }
        }
    }
    for (Index sidx : out_slots) {
        repl_outputs_->push_back(std::exchange(frame.slots.at(sidx), Value{}));
    }
}

void Machine::drain_session_channels() {
    if (!session_) return;
    for (auto& entry : session_->channels) {
        auto& ch = entry.second;
        while (!ch->buffer.empty()) {
            auto item = std::move(ch->buffer.front());
            ch->buffer.pop_front();
            if (item.boxed) {
                auto val = std::static_pointer_cast<Value>(item.boxed);
                drop_value(std::move(*val));
            }
        }
    }
}

const std::vector<FastInst>& Machine::get_fast_code(const Module& image, const Function& fn) {
    auto it = fast_cache_ptr_->find(&fn);
    if (it != fast_cache_ptr_->end()) return it->second;
    std::vector<FastInst> out;
    out.resize(fn.code.size());
    const auto slot_is = [&](Index idx, Type::Kind k) {
        return idx < fn.slots.size() && fn.slots[idx].kind == k;
    };
    for (std::size_t i = 0; i < fn.code.size(); ++i) {
        const Instruction& ins = fn.code[i];
        FastInst& fi = out[i];
        switch (ins.op) {
        case Op::Integer:
            if (ins.dst < fn.slots.size()) {
                switch (fn.slots[ins.dst].kind) {
                case Type::I8:  fi.op = FastOp::ConstI8;  break;
                case Type::I16: fi.op = FastOp::ConstI16; break;
                case Type::I32: fi.op = FastOp::ConstI32; break;
                case Type::U8:  fi.op = FastOp::ConstU8;  break;
                case Type::U16: fi.op = FastOp::ConstU16; break;
                case Type::Char:
                case Type::U32: fi.op = FastOp::ConstU32; break;
                case Type::USize:
                case Type::U64: fi.op = FastOp::ConstU64; break;
                case Type::I64: fi.op = FastOp::ConstI64; break;
                default: break;
                }
                if (fi.op != FastOp::Fallback) {
                    fi.dst = ins.dst;
                    fi.imm.i64 = ins.integer;
                }
            }
            break;
        case Op::String:
            if (ins.dst < fn.slots.size()) {
                fi.op = FastOp::ConstString;
                fi.dst = ins.dst;
            }
            break;
        case Op::Float:
            if (slot_is(ins.dst, Type::F64) && std::isfinite(ins.number)) {
                fi.op = FastOp::ConstF64;
                fi.dst = ins.dst;
                fi.imm.f64 = ins.number;
            }
            break;
        case Op::Boolean:
            fi.op = FastOp::ConstBool;
            fi.dst = ins.dst;
            fi.imm.i64 = ins.integer != 0 ? 1 : 0;
            break;
        case Op::Copy:
        case Op::Bind:
            if (ins.args.size() == 1 && ins.args[0] < fn.slots.size() && ins.dst < fn.slots.size() &&
                !image.owns(fn.slots[ins.args[0]]) && !image.owns(fn.slots[ins.dst])) {
                fi.op = FastOp::CopyScalar;
                fi.dst = ins.dst;
                fi.a = ins.args[0];
            }
            break;
        case Op::Scale:
            if (ins.args.size() == 1 && ins.offset == 0.0 && slot_is(ins.args[0], Type::F64) &&
                slot_is(ins.dst, Type::F64)) {
                fi.op = FastOp::ScaleMulF64;
                fi.dst = ins.dst;
                fi.a = ins.args[0];
                fi.imm.f64 = ins.number;
            }
            break;
        case Op::Unary:
            if (ins.args.size() == 1) {
                if (ins.text == "!" && slot_is(ins.args[0], Type::Bool)) {
                    fi.op = FastOp::NotBool;
                    fi.dst = ins.dst;
                    fi.a = ins.args[0];
                } else if (ins.text == "-" && slot_is(ins.args[0], Type::I32)) {
                    fi.op = FastOp::NegI32;
                    fi.dst = ins.dst;
                    fi.a = ins.args[0];
                } else if (ins.text == "-" && slot_is(ins.args[0], Type::F64)) {
                    fi.op = FastOp::NegF64;
                    fi.dst = ins.dst;
                    fi.a = ins.args[0];
                }
            }
            break;
        case Op::Binary:
            if (ins.args.size() == 2) {
                const Index lhs = ins.args[0];
                const Index rhs = ins.args[1];
                const std::string_view op = ins.text;
                if (slot_is(lhs, Type::I32) && slot_is(rhs, Type::I32)) {
                    if (op == "+") fi.op = FastOp::AddI32;
                    else if (op == "-") fi.op = FastOp::SubI32;
                    else if (op == "*") fi.op = FastOp::MulI32;
                    else if (op == "/") fi.op = FastOp::DivI32;
                    else if (op == "%") fi.op = FastOp::ModI32;
                    else if (op == "<") fi.op = FastOp::LtI32;
                    else if (op == "<=") fi.op = FastOp::LeI32;
                    else if (op == ">") fi.op = FastOp::GtI32;
                    else if (op == ">=") fi.op = FastOp::GeI32;
                    else if (op == "==") fi.op = FastOp::EqI32;
                    else if (op == "!=") fi.op = FastOp::NeI32;
                    if (fi.op != FastOp::Fallback) { fi.dst = ins.dst; fi.a = lhs; fi.b = rhs; }
                } else if (slot_is(lhs, Type::F64) && slot_is(rhs, Type::F64)) {
                    if (op == "+") fi.op = FastOp::AddF64;
                    else if (op == "-") fi.op = FastOp::SubF64;
                    else if (op == "*") fi.op = FastOp::MulF64;
                    else if (op == "/" && ins.integer == 0) fi.op = FastOp::DivF64;
                    else if (op == "<") fi.op = FastOp::LtF64;
                    else if (op == "<=") fi.op = FastOp::LeF64;
                    else if (op == ">") fi.op = FastOp::GtF64;
                    else if (op == ">=") fi.op = FastOp::GeF64;
                    else if (op == "==") fi.op = FastOp::EqF64;
                    else if (op == "!=") fi.op = FastOp::NeF64;
                    if (fi.op != FastOp::Fallback) { fi.dst = ins.dst; fi.a = lhs; fi.b = rhs; }
                } else if (slot_is(lhs, Type::U16) && slot_is(rhs, Type::U16)) {
                    if (op == "<") fi.op = FastOp::LtU16;
                    else if (op == "<=") fi.op = FastOp::LeU16;
                    else if (op == ">") fi.op = FastOp::GtU16;
                    else if (op == ">=") fi.op = FastOp::GeU16;
                    else if (op == "==") fi.op = FastOp::EqU16;
                    else if (op == "!=") fi.op = FastOp::NeU16;
                    if (fi.op != FastOp::Fallback) { fi.dst = ins.dst; fi.a = lhs; fi.b = rhs; }
                } else if (slot_is(lhs, Type::Bool) && slot_is(rhs, Type::Bool)) {
                    if (op == "==") fi.op = FastOp::EqBool;
                    else if (op == "!=") fi.op = FastOp::NeBool;
                    if (fi.op != FastOp::Fallback) { fi.dst = ins.dst; fi.a = lhs; fi.b = rhs; }
                }
            }
            break;
        case Op::TextParseIntOk:
            if (ins.args.size() == 1 && ins.dst < fn.slots.size()) {
                fi.op = FastOp::TextParseIntOk;
                fi.dst = ins.dst;
                fi.a = ins.args[0];
                fi.imm.i64 = ins.integer;
            }
            break;
        case Op::TextParseIntValue:
            if (ins.args.size() == 1 && ins.dst < fn.slots.size() && ins.integer >= 0 && ins.integer <= 7) {
                fi.op = FastOp::TextParseIntValue;
                fi.dst = ins.dst;
                fi.a = ins.args[0];
                fi.imm.i64 = ins.integer;
            }
            break;
        case Op::Field:
            if (ins.args.size() == 1 && ins.dst < fn.slots.size() &&
                ins.args[0] < fn.slots.size() && fn.slots[ins.args[0]].kind != Type::Ref) {
                fi.op = FastOp::FieldRead;
                fi.dst = ins.dst;
                fi.a = ins.args[0];
                fi.b = ins.target;
            }
            break;
        case Op::Guard:
            if (ins.args.size() == 1 && slot_is(ins.args[0], Type::Bool)) {
                fi.op = FastOp::GuardCheck;
                fi.a = ins.args[0];
            }
            break;
        case Op::Branch:
            if (ins.args.size() == 1 && slot_is(ins.args[0], Type::Bool)) {
                fi.op = FastOp::BranchBool;
                fi.a = ins.args[0];
                fi.b = ins.target;
                fi.dst = ins.otherwise;
            }
            break;
        case Op::Jump:
            fi.op = FastOp::Jump;
            fi.dst = ins.target;
            break;
        case Op::RangeHasNext:
            if (ins.args.size() == 1) {
                fi.op = FastOp::RangeHasNext;
                fi.dst = ins.dst;
                fi.a = ins.args[0];
            }
            break;
        case Op::RangeTake:
            if (ins.args.size() == 1) {
                fi.op = FastOp::RangeTake;
                fi.dst = ins.dst;
                fi.a = ins.args[0];
            }
            break;
        case Op::Call:
            if (!ins.local_closure_call && ins.target < image.functions.size() && ins.args.size() <= 2) {
                const Function& callee = image.functions[ins.target];
                if (callee.owners.empty() && callee.parameters == ins.args.size() &&
                    callee.parameters <= callee.slots.size()) {
                    fi.op = FastOp::CallSimple;
                    fi.argc = static_cast<std::uint8_t>(ins.args.size());
                    fi.dst = ins.dst;
                    fi.a = ins.args.size() >= 1 ? ins.args[0] : none;
                    fi.b = ins.args.size() >= 2 ? ins.args[1] : none;
                    fi.imm.i64 = static_cast<std::int64_t>(ins.target);
                }
            }
            break;
        case Op::Return:
            if (fn.owners.empty() && fn.protected_result == none) {
                fi.op = FastOp::ReturnSimple;
                fi.argc = ins.args.empty() ? 0 : 1;
                fi.a = ins.args.empty() ? none : ins.args[0];
            }
            break;
        default:
            break;
        }
    }
    return fast_cache_ptr_->emplace(&fn, std::move(out)).first->second;
}

void Machine::set_i32(Value& slot, std::int32_t v) noexcept {
    if (auto* p = std::get_if<std::int32_t>(&slot)) *p = v;
    else slot.emplace<std::int32_t>(v);
}

void Machine::set_f64(Value& slot, double v) noexcept {
    if (auto* p = std::get_if<double>(&slot)) *p = v;
    else slot.emplace<double>(v);
}

void Machine::set_bool(Value& slot, bool v) noexcept {
    if (auto* p = std::get_if<bool>(&slot)) *p = v;
    else slot.emplace<bool>(v);
}

std::istream& Machine::input_stream() const {
    return (session_ && session_->options.input) ? *session_->options.input : std::cin;
}

void Machine::store_live_io_result(Frame& frame, const Instruction& inst, live_io::Result result) {
    std::optional<Position> arg_taint;
    if (precision_) {
        arg_taint = precision_->any_arg_taint(frame, inst);
    }
    if (result.resource) {
        auto object = std::make_shared<Object>();
        object->origin = frame.image;
        object->type = frame.function->slots.at(inst.dst);
        object->created = inst.pos;
        object->resource = std::move(result.resource);
        store(frame, inst.dst, std::move(object));
    } else if (result.text) {
        store(frame, inst.dst, std::move(*result.text));
    } else if (result.has_i64) {
        if (inst.dst != none) store(frame, inst.dst, result.integer64);
    } else if (inst.dst != none) {
        store(frame, inst.dst, result.integer);
    }
    if (precision_ && arg_taint.has_value()) {
        const auto op = static_cast<live_io::Op>(inst.integer);
        const bool dst_propagates =
            op == live_io::Op::BytesFromText || op == live_io::Op::BytesToText ||
            op == live_io::Op::JsonGetStr || op == live_io::Op::JsonEscape ||
            op == live_io::Op::JsonGetNumStr || op == live_io::Op::MapGet;
        if (dst_propagates && inst.dst != none) {
            const std::uint64_t dst_alloc =
                inst.dst < frame.slot_alloc_ids.size() ? frame.slot_alloc_ids[inst.dst] : 0;
            precision_->set_slot_taint(frame.precise_frame_id, inst.dst, dst_alloc, *arg_taint);
            if (inst.dst < frame.slots.size()) {
                if (auto* obj = std::get_if<ObjectHandle>(&frame.slots[inst.dst]); obj != nullptr && *obj != nullptr) {
                    precision_->ensure_object_allocs(**obj);
                    precision_->set_alloc_taint((*obj)->alloc_id, *arg_taint);
                }
            }
        }
        if ((op == live_io::Op::BytesPush || op == live_io::Op::MapSet) && !inst.args.empty()) {
            const Index container_slot = inst.args[0];
            const std::uint64_t container_alloc =
                container_slot < frame.slot_alloc_ids.size() ? frame.slot_alloc_ids[container_slot] : 0;
            precision_->set_slot_taint(frame.precise_frame_id, container_slot, container_alloc, *arg_taint);
            if (container_slot < frame.slots.size()) {
                if (auto* obj = std::get_if<ObjectHandle>(&frame.slots[container_slot]);
                    obj != nullptr && *obj != nullptr) {
                    precision_->ensure_object_allocs(**obj);
                    precision_->set_alloc_taint((*obj)->alloc_id, *arg_taint);
                }
            }
        }
    }
}

void Machine::hit(std::string_view event, Position pos) {
    if (hits_ != nullptr) write_hit(module_, out_, *hits_, event, pos);
}

[[noreturn]] void Machine::fail(const char* kind, Position pos, std::string message) {
    out_.flush();
    if (unwinding_ == 0 && panic_notifier_) {
        auto notifier = std::move(panic_notifier_);
        panic_notifier_ = {};
        notifier();
    }
    panic(kind, pos);
    throw Diagnostic{pos, "E_RUNTIME", std::move(message)};
}

[[noreturn]] void Machine::halt(const Diagnostic& secondary) {
    out_.flush();
    throw Halt{Diagnostic{secondary.pos, "E_RUNTIME",
                          "double panic while unwinding: " + secondary.message}};
}

std::vector<Value> Machine::acquire_slots(std::size_t count) {
    std::vector<Value> slots;
    if (!slot_pool_.empty()) {
        slots = std::move(slot_pool_.back());
        slot_pool_.pop_back();
    }
    slots.resize(count);
    return slots;
}

void Machine::pop_frame() {
    if (precision_) precision_->on_pop_frame(frames_.back());
    auto slots = std::move(frames_.back().slots);
    frames_.pop_back();
    slots.clear();
    if (slot_pool_.size() < 64) slot_pool_.push_back(std::move(slots));
}

void Machine::push_frame(const Module& origin, Index index, Index result_slot,
                std::shared_ptr<const CodeRevision> local_closure_image) {
    const Module* image = &origin;
    unsigned revision = 1;
    std::shared_ptr<int> lease;
    auto retained = local_closure_image ? std::move(local_closure_image) : job_image_;
    if (debugger_ && debugger_->live) {
        auto& live = *debugger_->live;
        const Function& declared = origin.functions.at(index);
        if (!retained) {
            retained = live.image();
            lease = live.retain_async(declared.pos.file, declared.name);
            // 다른 판의 모듈 함수는 새 인덱스로 다시 찾는다.
            index = retained->functions.at({declared.pos.file, declared.name});
        }
        image = &retained->code;
        revision = retained->id;
    }
    const Function& fn = image->functions.at(index);
    const bool in_phi_map = fn.phi_map_body || (!frames_.empty() && frames_.back().in_phi_map);
    frames_.push_back(Frame{image, &fn, revision, std::move(retained), std::move(lease), acquire_slots(fn.slots.size()),
                            0, result_slot, debugger_ ? debugger_->frame_started() : 0, none, none, {}, in_phi_map, 0, {}});
    if (precision_) precision_->on_push_frame(frames_.back());
    if (debugger_ && debugger_->live && !job_image_)
        frames_.back().call_lease = debugger_->live->retain_call_requirements(fn.call_requirements);
}

std::string Machine::sanitize_debug_text(std::string_view raw) {
    constexpr std::size_t max_chars = 128;
    constexpr char hex[] = "0123456789abcdef";
    std::string out = "\"";
    std::size_t count = 0;
    bool truncated = false;
    for (unsigned char c : raw) {
        if (count >= max_chars) {
            truncated = true;
            break;
        }
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20 || c == 0x7f) {
                out += "\\x";
                out += hex[(c >> 4) & 0xf];
                out += hex[c & 0xf];
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
        ++count;
    }
    if (truncated) out += "...";
    out.push_back('"');
    return out;
}

std::string Machine::debug_type_name(const Module& module, Type type, std::string_view unit, bool masked) {
    auto with_unit = [&](std::string base) {
        if (!unit.empty()) base += " [" + std::string(unit) + "]";
        return base;
    };
    if (masked || type.kind == Type::Phi) {
        if (type.kind == Type::PatientId) return "PatientId";
        if (type.kind == Type::Phi) return "Phi";
        return "Phi<" + debug_type_name(module, type, unit, false) + ">";
    }
    switch (type.kind) {
    case Type::Unit: return "void";
    case Type::I8: return "i8";
    case Type::I16: return "i16";
    case Type::I32: return with_unit("i32");
    case Type::I64: return with_unit("i64");
    case Type::U8: return "u8";
    case Type::U16: return "u16";
    case Type::U32: return "u32";
    case Type::U64: return "u64";
    case Type::USize: return "usize";
    case Type::Char: return "char";
    case Type::F64: return with_unit("f64");
    case Type::F32: return with_unit("f32");
    case Type::Bool: return "bool";
    case Type::Text: return "str";
    case Type::Range: return "Range";
    case Type::PatientId: return "PatientId";
    case Type::Atomic: return "AtomicI32";
    case Type::Channel: return "Channel<i32>";
    case Type::TaskScope: return "TaskScope";
    case Type::CellRef: return "CellRef";
    case Type::Ref: {
        if (type.shape >= module.refs.size()) return "&?";
        const RefShape& rf = module.refs[type.shape];
        return std::string(rf.is_mut ? "&mut " : "&") + debug_type_name(module, rf.element, "", false);
    }
    case Type::FnPtr: return "fn(...)";
    case Type::RawPtr: return "RawPtr";
    case Type::PointLps:
    case Type::PointRas:
    case Type::PointSpace: return std::string(module.spatial_label(type));
    case Type::AffineLpsRas:
    case Type::AffineRasLps: return std::string(spatial_label(type));
    case Type::Array: {
        if (type.shape >= module.arrays.size()) return "[?; 0]";
        const ArrayShape& arr = module.arrays[type.shape];
        return "[" + debug_type_name(module, arr.element, arr.element_unit, arr.element_protected) + "; " +
               std::to_string(arr.length) + "]";
    }
    case Type::Slice: {
        if (type.shape >= module.slices.size()) return "&[?]";
        const SliceShape& sl = module.slices[type.shape];
        return std::string(sl.is_mut ? "&mut [" : "&[") +
               debug_type_name(module, sl.element, sl.element_unit, sl.element_protected) + "]";
    }
    case Type::Struct: {
        if (type.shape >= module.structures.size()) return "struct";
        const StructShape& sh = module.structures[type.shape];
        if (sh.vector_element)
            return "Vec<" + debug_type_name(module, *sh.vector_element, sh.vector_element_unit,
                                            sh.vector_element_protected) +
                   ">";
        if (sh.is_tuple) {
            std::string out = "(";
            for (std::size_t i = 0; i < sh.fields.size(); ++i) {
                if (i > 0) out += ", ";
                const std::string_view u = i < sh.field_units.size() ? std::string_view(sh.field_units[i]) : "";
                const bool p = i < sh.field_protected.size() ? sh.field_protected[i] : false;
                out += debug_type_name(module, sh.fields[i], u, p);
            }
            if (sh.fields.size() == 1) out += ",";
            out.push_back(')');
            return out;
        }
        if (sh.is_arc && !sh.fields.empty()) {
            const std::string_view u = !sh.field_units.empty() ? std::string_view(sh.field_units[0]) : "";
            const bool p = !sh.field_protected.empty() ? sh.field_protected[0] : false;
            return "Arc<" + debug_type_name(module, sh.fields[0], u, p) + ">";
        }
        return !sh.name.empty() ? sh.name : "struct";
    }
    default: return "opaque";
    }
}

Machine::RenderedValue Machine::render_value(const Module& module, const Value& value, Type type, std::string_view unit,
                           bool masked, int depth) const {
    constexpr int kMaxRenderDepth = 6;
    constexpr std::size_t kMaxCollectionItems = 32;
    constexpr std::size_t kMaxSummaryItems = 6;
    // Never leak PHI / PatientId contents even if the user requested --show-strings.
    if (masked || type.kind == Type::Phi || type.kind == Type::PatientId) return {"<masked>"};
    if (type.kind == Type::Unit) return {"()"};
    if (std::holds_alternative<std::monostate>(value))
        return {module.owns(type) ? "<moved>" : "<uninitialized>"};
    switch (type.kind) {
    case Type::Text:
        if (!show_strings_) return {"<masked>"};
        return {sanitize_debug_text(as<std::string>(value))};
    case Type::RawPtr: return {as<RawPtrValue>(value).cell ? "<ptr>" : "null"};
    case Type::FnPtr: return {"<fn>"};
    case Type::Ref: return {"<ref>"};
    case Type::Char:
        return {salus::format_char_literal(as<std::uint32_t>(value))};
    case Type::I8: case Type::I16: case Type::I32: case Type::I64:
    case Type::U8: case Type::U16: case Type::U32: case Type::U64:
    case Type::USize:
    case Type::Range:
    case Type::Bool:
    case Type::F64: case Type::F32:
    case Type::PointLps:
    case Type::PointRas:
    case Type::PointSpace:
    case Type::AffineLpsRas:
    case Type::AffineRasLps: {
        std::string text;
        display(module, text, type, unit, value);
        return {std::move(text)};
    }
    case Type::Array: {
        if (type.shape >= module.arrays.size()) return {"<opaque>"};
        const ArrayShape& shape = module.arrays[type.shape];
        const std::size_t len = shape.length > 0 ? static_cast<std::size_t>(shape.length) : 0;
        const ObjectHandle* obj_ptr = std::get_if<ObjectHandle>(&value);
        const ArrayHandle* arr_ptr = std::get_if<ArrayHandle>(&value);
        if (obj_ptr) {
            if (!*obj_ptr || (*obj_ptr)->released) return {"<moved>"};
        } else if (arr_ptr) {
            if (!*arr_ptr) return {"<moved>"};
        } else {
            return {"<opaque>"};
        }
        if (depth >= kMaxRenderDepth) return {"[... (" + std::to_string(len) + ")]"};
        const std::string elem_type =
            debug_type_name(module, shape.element, shape.element_unit, shape.element_protected);
        std::string summary = "[";
        std::vector<DebugLocal> children;
        const std::size_t shown = std::min(len, kMaxCollectionItems);
        children.reserve(shown + (len > kMaxCollectionItems ? 1 : 0));
        for (std::size_t i = 0; i < shown; ++i) {
            const Value* elem_val = nullptr;
            if (obj_ptr) {
                if (i < (*obj_ptr)->children.size()) elem_val = &(*obj_ptr)->children[i];
            } else {
                const auto& els = (*arr_ptr)->elements;
                if (els.size() == 1) elem_val = &els[0];
                else if (i < els.size()) elem_val = &els[i];
            }
            RenderedValue rv =
                elem_val ? render_value(module, *elem_val, shape.element, shape.element_unit,
                                        shape.element_protected, depth + 1)
                         : RenderedValue{"<uninitialized>"};
            if (i < kMaxSummaryItems) {
                if (i > 0) summary += ", ";
                summary += rv.text;
            }
            DebugLocal child;
            child.name = "[" + std::to_string(i) + "]";
            child.type = elem_type;
            child.value = rv.text;
            child.children = std::move(rv.children);
            children.push_back(std::move(child));
        }
        if (len > kMaxSummaryItems) summary += ", ... (+" + std::to_string(len - kMaxSummaryItems) + " more)";
        summary += "]";
        if (len > kMaxCollectionItems) {
            DebugLocal trunc;
            trunc.name = "...";
            trunc.value = "<truncated " + std::to_string(len - kMaxCollectionItems) + " more>";
            children.push_back(std::move(trunc));
        }
        return {std::move(summary), std::move(children)};
    }
    case Type::Slice: {
        if (type.shape >= module.slices.size()) return {"<opaque>"};
        const SliceShape& sl = module.slices[type.shape];
        const auto* slice_ptr = std::get_if<SliceValue>(&value);
        if (!slice_ptr) return {"<opaque>"};
        if (slice_ptr->object && slice_ptr->object->released) return {"<moved>"};
        const std::size_t len = slice_ptr->length > 0 ? static_cast<std::size_t>(slice_ptr->length) : 0;
        if (depth >= kMaxRenderDepth) return {"[... (" + std::to_string(len) + ")]"};
        const std::string elem_type = debug_type_name(module, sl.element, sl.element_unit, sl.element_protected);
        std::string summary = "[";
        std::vector<DebugLocal> children;
        const std::size_t shown = std::min(len, kMaxCollectionItems);
        children.reserve(shown + (len > kMaxCollectionItems ? 1 : 0));
        for (std::size_t i = 0; i < shown; ++i) {
            const std::size_t pos_idx = static_cast<std::size_t>(slice_ptr->offset) + i;
            const Value* elem_val = nullptr;
            if (slice_ptr->single_cell) {
                if (pos_idx == 0) elem_val = static_cast<const Value*>(slice_ptr->single_cell);
            } else if (slice_ptr->object) {
                if (pos_idx < slice_ptr->object->children.size()) elem_val = &slice_ptr->object->children[pos_idx];
            } else if (slice_ptr->array) {
                const auto& els = slice_ptr->array->elements;
                if (els.size() == 1) elem_val = &els[0];
                else if (pos_idx < els.size()) elem_val = &els[pos_idx];
            }
            RenderedValue rv = elem_val
                ? render_value(module, *elem_val, sl.element, sl.element_unit, sl.element_protected, depth + 1)
                : RenderedValue{"<uninitialized>"};
            if (i < kMaxSummaryItems) {
                if (i > 0) summary += ", ";
                summary += rv.text;
            }
            DebugLocal child;
            child.name = "[" + std::to_string(i) + "]";
            child.type = elem_type;
            child.value = rv.text;
            child.children = std::move(rv.children);
            children.push_back(std::move(child));
        }
        if (len > kMaxSummaryItems) summary += ", ... (+" + std::to_string(len - kMaxSummaryItems) + " more)";
        summary += "]";
        if (len > kMaxCollectionItems) {
            DebugLocal trunc;
            trunc.name = "...";
            trunc.value = "<truncated " + std::to_string(len - kMaxCollectionItems) + " more>";
            children.push_back(std::move(trunc));
        }
        return {std::move(summary), std::move(children)};
    }
    case Type::Struct: {
        if (type.shape >= module.structures.size()) return {"<opaque>"};
        const StructShape& shape = module.structures[type.shape];
        if (shape.is_secret) return {"<secret>"};
        if (shape.opaque_resource || shape.sync_kind != StructShape::SyncKind::None || shape.is_closure)
            return {"<opaque>"};
        const auto* obj_ptr = std::get_if<ObjectHandle>(&value);
        if (!obj_ptr || !*obj_ptr || (*obj_ptr)->released) return {"<moved>"};
        const Object& obj = **obj_ptr;

        if (shape.is_arc) {
            if (!obj.arc || !obj.arc->box || obj.arc->box->released || obj.arc->box->children.empty() ||
                shape.fields.empty())
                return {"<opaque>"};
            if (depth >= kMaxRenderDepth) return {"Arc(...)"};
            const std::string_view fu = !shape.field_units.empty() ? std::string_view(shape.field_units[0]) : "";
            const bool fp = !shape.field_protected.empty() ? shape.field_protected[0] : false;
            RenderedValue inner = render_value(module, obj.arc->box->children[0], shape.fields[0], fu, fp, depth + 1);
            DebugLocal child;
            child.name = "value";
            child.type = debug_type_name(module, shape.fields[0], fu, fp);
            child.value = inner.text;
            child.children = std::move(inner.children);
            return {"Arc(" + child.value + ")", {std::move(child)}};
        }

        if (shape.vector_element) {
            std::vector<const Value*> active;
            active.reserve(obj.children.size());
            for (std::size_t i = 0; i < obj.children.size(); ++i) {
                if (!obj.retain_gap.is_gap(i)) active.push_back(&obj.children[i]);
            }
            const std::size_t len = active.size();
            if (depth >= kMaxRenderDepth) return {"Vec(len=" + std::to_string(len) + ")"};
            const std::string elem_type = debug_type_name(
                module, *shape.vector_element, shape.vector_element_unit, shape.vector_element_protected);
            std::string summary = "Vec(len=" + std::to_string(len) + ") [";
            std::vector<DebugLocal> children;
            const std::size_t shown = std::min(len, kMaxCollectionItems);
            children.reserve(shown + (len > kMaxCollectionItems ? 1 : 0));
            for (std::size_t i = 0; i < shown; ++i) {
                RenderedValue rv = render_value(
                    module, *active[i], *shape.vector_element, shape.vector_element_unit,
                    shape.vector_element_protected, depth + 1);
                if (i < kMaxSummaryItems) {
                    if (i > 0) summary += ", ";
                    summary += rv.text;
                }
                DebugLocal child;
                child.name = "[" + std::to_string(i) + "]";
                child.type = elem_type;
                child.value = rv.text;
                child.children = std::move(rv.children);
                children.push_back(std::move(child));
            }
            if (len > kMaxSummaryItems)
                summary += ", ... (+" + std::to_string(len - kMaxSummaryItems) + " more)";
            summary += "]";
            if (len > kMaxCollectionItems) {
                DebugLocal trunc;
                trunc.name = "...";
                trunc.value = "<truncated " + std::to_string(len - kMaxCollectionItems) + " more>";
                children.push_back(std::move(trunc));
            }
            return {std::move(summary), std::move(children)};
        }

        if (!shape.variants.empty()) {
            if (obj.children.empty() || !std::holds_alternative<std::int32_t>(obj.children[0]))
                return {"<opaque>"};
            const std::int32_t raw_tag = std::get<std::int32_t>(obj.children[0]);
            if (raw_tag < 0 || static_cast<std::size_t>(raw_tag) >= shape.variants.size())
                return {"<opaque>"};
            const std::size_t tag = static_cast<std::size_t>(raw_tag);
            const std::string vname =
                (tag < shape.variant_names.size() && !shape.variant_names[tag].empty())
                    ? shape.variant_names[tag]
                    : ("variant_" + std::to_string(tag));
            const std::string prefix = !shape.name.empty() ? (shape.name + "::") : "";
            const auto& vtypes = shape.variants[tag];
            if (vtypes.size() <= 1) return {prefix + vname};
            if (depth >= kMaxRenderDepth) return {prefix + vname + "(...)"};
            const bool is_struct_var = tag < shape.variant_is_struct.size() && shape.variant_is_struct[tag];
            std::string summary = prefix + vname + (is_struct_var ? " { " : "(");
            std::vector<DebugLocal> children;
            for (std::size_t j = 1; j < vtypes.size(); ++j) {
                const std::string fname =
                    (tag < shape.variant_field_names.size() && j < shape.variant_field_names[tag].size())
                        ? shape.variant_field_names[tag][j]
                        : ("_" + std::to_string(j - 1));
                const std::string_view fu =
                    (tag < shape.variant_field_units.size() && j < shape.variant_field_units[tag].size())
                        ? std::string_view(shape.variant_field_units[tag][j])
                        : "";
                const bool fp =
                    (tag < shape.variant_field_protected.size() && j < shape.variant_field_protected[tag].size())
                        ? shape.variant_field_protected[tag][j]
                        : false;
                RenderedValue rv =
                    j < obj.children.size()
                        ? render_value(module, obj.children[j], vtypes[j], fu, fp, depth + 1)
                        : RenderedValue{"<uninitialized>"};
                if (j > 1) summary += ", ";
                if (is_struct_var) summary += fname + ": ";
                summary += rv.text;
                DebugLocal child;
                child.name = fname;
                child.type = debug_type_name(module, vtypes[j], fu, fp);
                child.value = rv.text;
                child.children = std::move(rv.children);
                children.push_back(std::move(child));
            }
            summary += is_struct_var ? " }" : ")";
            return {std::move(summary), std::move(children)};
        }

        if (shape.is_tuple) {
            if (shape.fields.empty()) return {"()"};
            if (depth >= kMaxRenderDepth) return {"(...)"};
            std::string summary = "(";
            std::vector<DebugLocal> children;
            const std::size_t shown = std::min(shape.fields.size(), kMaxCollectionItems);
            for (std::size_t i = 0; i < shown; ++i) {
                const std::string_view fu =
                    i < shape.field_units.size() ? std::string_view(shape.field_units[i]) : "";
                const bool fp = i < shape.field_protected.size() ? shape.field_protected[i] : false;
                RenderedValue rv =
                    i < obj.children.size()
                        ? render_value(module, obj.children[i], shape.fields[i], fu, fp, depth + 1)
                        : RenderedValue{"<uninitialized>"};
                if (i < kMaxSummaryItems) {
                    if (i > 0) summary += ", ";
                    summary += rv.text;
                }
                DebugLocal child;
                child.name = "_" + std::to_string(i);
                child.type = debug_type_name(module, shape.fields[i], fu, fp);
                child.value = rv.text;
                child.children = std::move(rv.children);
                children.push_back(std::move(child));
            }
            if (shape.fields.size() == 1) summary += ",";
            else if (shape.fields.size() > kMaxSummaryItems)
                summary += ", ... (+" + std::to_string(shape.fields.size() - kMaxSummaryItems) + " more)";
            summary.push_back(')');
            return {std::move(summary), std::move(children)};
        }

        // Preserve zero-field nominal guards/markers as <opaque>.
        if (shape.fields.empty()) return {"<opaque>"};
        if (depth >= kMaxRenderDepth)
            return {(shape.name.empty() ? std::string("struct") : shape.name) + " { ... }"};
        std::string summary = shape.name.empty() ? "{ " : (shape.name + " { ");
        std::vector<DebugLocal> children;
        const std::size_t shown = std::min(shape.fields.size(), kMaxCollectionItems);
        for (std::size_t i = 0; i < shown; ++i) {
            const std::string fname =
                (i < shape.field_names.size() && !shape.field_names[i].empty())
                    ? shape.field_names[i]
                    : ("_" + std::to_string(i));
            const std::string_view fu =
                i < shape.field_units.size() ? std::string_view(shape.field_units[i]) : "";
            const bool fp = i < shape.field_protected.size() ? shape.field_protected[i] : false;
            RenderedValue rv =
                i < obj.children.size()
                    ? render_value(module, obj.children[i], shape.fields[i], fu, fp, depth + 1)
                    : RenderedValue{"<uninitialized>"};
            if (i < kMaxSummaryItems) {
                if (i > 0) summary += ", ";
                summary += fname + ": " + rv.text;
            }
            DebugLocal child;
            child.name = fname;
            child.type = debug_type_name(module, shape.fields[i], fu, fp);
            child.value = rv.text;
            child.children = std::move(rv.children);
            children.push_back(std::move(child));
        }
        if (shape.fields.size() > kMaxSummaryItems)
            summary += ", ... (+" + std::to_string(shape.fields.size() - kMaxSummaryItems) + " more)";
        summary += " }";
        return {std::move(summary), std::move(children)};
    }
    default: return {"<opaque>"};
    }
}

Machine::RenderedValue Machine::render(const Frame& frame, const Binding& binding) const {
    if (binding.slot == none) return {"()"};
    if (frame.in_phi_map || binding.masked) return {"<masked>"};
    const Type type = frame.function->slots.at(binding.slot);
    const Value& value = slot(frame, binding.slot);
    if (type.kind != Type::Unit && std::holds_alternative<std::monostate>(value)) {
        return {frame.image->owns(type) ? "<moved>" : "<uninitialized>"};
    }
    if (binding.type == "task::Priority")
        return {"task::Priority::" + std::string(job_priority_names.at(std::get<std::int32_t>(value)))};
    RenderedValue rv = render_value(*frame.image, value, type, binding.unit, false, 0);
    if (precision_ && precision_->get_slot_taint(frame.precise_frame_id, binding.slot).has_value()) {
        rv.text += " [phi-tainted]";
    }
    return rv;
}

std::vector<DebugFrame> Machine::debug_stack(std::optional<Position> fault) const {
    std::vector<DebugFrame> stack;
    for (auto frame = frames_.rbegin(); frame != frames_.rend(); ++frame) {
        const Function& fn = *frame->function;
        DebugFrame entry{frame->debug_id, fn.name, fn.pos, {}, frame->revision, fn.pos.file};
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
            RenderedValue rv = render(*frame, binding);
            DebugLocal local;
            local.name = binding.name;
            local.type = binding.type;
            local.value = std::move(rv.text);
            local.children = std::move(rv.children);
            if (binding.slot != none && fn.slots.at(binding.slot) == Type::Atomic) {
                if (auto cell = std::get_if<std::int32_t>(&slot(*frame, binding.slot))) local.atomic = *cell;
            }
            entry.locals.push_back(std::move(local));
        }
        stack.push_back(std::move(entry));
    }
    return stack;
}

void Machine::panic(const char* kind, Position pos) {
    if (!debugger_) return;
    out_.flush();
    const DebugSite at{task_, frames_.back().debug_id, frames_.size(), pos, false, nullptr, frames_.back().revision,
                       debugger_->stop_started()};
    debugger_->panic(at, kind, unwinding_ > 0, [this, pos] { return debug_stack(pos); });
}

bool Machine::test_condition(const Frame& frame, const DebugPredicate& predicate) const {
    verify_condition_entry_or_throw(predicate.code, predicate.inputs.size());
    if (frame.in_phi_map) throw Diagnostic{{}, "E_DEBUG", "scalar unavailable"};
    std::vector<Value> arguments;
    for (Index index : predicate.inputs) {
        const Value& value = slot(frame, index);
        if (!std::holds_alternative<std::int32_t>(value) && !std::holds_alternative<double>(value) &&
            !std::holds_alternative<float>(value) && !std::holds_alternative<bool>(value)) throw Diagnostic{{}, "E_DEBUG", "scalar unavailable"};
        arguments.push_back(value);
    }
    std::ostringstream sink;
    Machine isolated(predicate.code, sink, sink, nullptr, nullptr);
    return std::get<bool>(isolated.run_task(predicate.code.entry, std::move(arguments)));
}

void Machine::site(Frame& frame, const Instruction& inst) {
    const Position previous = frame.site == none ? Position{0, 0} : frame.function->code.at(frame.site).pos;
    frame.site = frame.pc;
    if (!debugger_) return;
    out_.flush(); // 지금까지의 프로그램 출력이 정지보다 앞선다.
    const bool entry = previous.file != inst.pos.file || previous.line != inst.pos.line ||
                       inst.pos.column <= previous.column;
    debugger_->site({task_, frame.debug_id, frames_.size(), inst.pos, entry, &inst, frame.revision,
                     debugger_->stop_started()},
                    [this] { return debug_stack(); },
                    [&](const DebugPredicate& predicate) { return test_condition(frame, predicate); });
}

const Value& Machine::slot(const Frame& frame, Index index) {
    if (index >= frame.slots.size()) {
        throw std::logic_error("mir::run: slot index out of range");
    }
    return frame.slots[index];
}

const Value& Machine::arg(const Frame& frame, const Instruction& inst, std::size_t i) {
    if (i >= inst.args.size()) {
        throw std::logic_error("mir::run: missing instruction operand");
    }
    return slot(frame, inst.args[i]);
}

void Machine::store(Frame& frame, Index dst, Value value) {
    if (dst == none) {
        return;
    }
    if (dst >= frame.slots.size()) {
        throw std::logic_error("mir::run: destination slot out of range");
    }
    if (precision_) {
        const std::uint64_t alloc_id = dst < frame.slot_alloc_ids.size() ? frame.slot_alloc_ids[dst] : 0;
        precision_->on_owner_write(alloc_id);
        precision_->clear_slot_taint(frame.precise_frame_id, dst, alloc_id);
    }
    frame.slots[dst] = std::move(value);
}

void Machine::propagate_slot_taint(Frame& frame, Index dst, std::optional<Position> origin) {
    if (!precision_ || dst == none || !origin.has_value()) return;
    const std::uint64_t alloc_id = dst < frame.slot_alloc_ids.size() ? frame.slot_alloc_ids[dst] : 0;
    precision_->set_slot_taint(frame.precise_frame_id, dst, alloc_id, *origin);
}

void Machine::check_precise_access(const RawPtrValue& rp, bool is_write, std::optional<Type> access_type,
                                   std::size_t count, Position pos) {
    if (!precision_) return;
    std::string err;
    if (!precision_->check_access(rp, is_write, access_type, count, err)) {
        hit("panic.precision_ub", pos);
        fail("precision_ub", pos, std::move(err));
    }
}

bool Machine::try_eval_builtin_crypto_extern(Frame& frame, const Instruction& inst, const Module::ExternDecl& ext) {
    if (ext.params.size() != inst.args.size()) return false;
    const auto to_crypto_kind = [&](Type t, salus::native::CryptoArgKind& out) {
        switch (t.kind) {
        case Type::Text:
        case Type::PatientId:
            out = salus::native::CryptoArgKind::Text;
            return true;
        case Type::Struct:
            if (t.shape < frame.image->structures.size() && frame.image->structures[t.shape].is_secret) {
                out = salus::native::CryptoArgKind::Text;
                return true;
            }
            return false;
        case Type::I64:
            out = salus::native::CryptoArgKind::I64;
            return true;
        case Type::I32:
            out = salus::native::CryptoArgKind::I32;
            return true;
        default:
            return false;
        }
    };
    salus::native::CryptoArgKind res_kind = salus::native::CryptoArgKind::Text;
    if (!to_crypto_kind(ext.result, res_kind)) return false;
    std::vector<std::string> temp_secrets;
    temp_secrets.reserve(inst.args.size());
    struct WipeTempSecrets {
        std::vector<std::string>& bufs;
        ~WipeTempSecrets() noexcept {
            for (std::string& s : bufs) {
                if (!s.empty()) {
                    crypto_wipe(s.data(), s.size());
                    std::atomic_signal_fence(std::memory_order_seq_cst);
                    s.clear();
                }
            }
        }
    } wipe_guard{temp_secrets};
    std::vector<salus::native::BuiltinCryptoArg> crypto_args(inst.args.size());
    for (std::size_t i = 0; i < inst.args.size(); ++i) {
        salus::native::CryptoArgKind ak = salus::native::CryptoArgKind::Text;
        if (!to_crypto_kind(ext.params[i], ak)) return false;
        crypto_args[i].kind = ak;
        const Value& v = arg(frame, inst, i);
        if (ext.params[i].kind == Type::PatientId) {
            crypto_args[i].text = &as<Protected>(v).bytes;
        } else if (ext.params[i].kind == Type::Struct) {
            const auto& obj = as<ObjectHandle>(v);
            const auto* sec = obj ? dynamic_cast<const VmSecretResource*>(obj->sync_resource.get()) : nullptr;
            temp_secrets.emplace_back(
                sec ? std::string(reinterpret_cast<const char*>(sec->bytes.data()), sec->bytes.size())
                    : std::string{});
            crypto_args[i].text = &temp_secrets.back();
        } else if (ak == salus::native::CryptoArgKind::Text) {
            crypto_args[i].text = &as<std::string>(v);
        } else if (ak == salus::native::CryptoArgKind::I64) {
            crypto_args[i].i64 = as<std::int64_t>(v);
        } else {
            crypto_args[i].i32 = as<std::int32_t>(v);
        }
    }
    salus::native::BuiltinCryptoResult res;
    if (!salus::native::try_call_builtin_crypto_extern(
            ext.name, res_kind, crypto_args.data(), crypto_args.size(), res)) {
        return false;
    }
    if (res.is_i32) {
        store(frame, inst.dst, res.i32);
    } else {
        store(frame, inst.dst, std::move(res.text));
    }
    return true;
}

Value Machine::take(Frame& frame, Index index) {
    if (index >= frame.slots.size()) {
        throw std::logic_error("mir::run: slot index out of range");
    }
    return std::exchange(frame.slots[index], Value{});
}

Value Machine::operand(Frame& frame, const Instruction& inst, std::size_t arg_index,
              const Function* indirect_callee) {
    if (salus::mir::arg_transfers_ownership(*frame.image, *frame.function, inst, arg_index, indirect_callee)) {
        return take(frame, inst.args.at(arg_index));
    }
    return slot(frame, inst.args.at(arg_index));
}

void Machine::drop_value(Value value) {
    if (auto* object = std::get_if<ObjectHandle>(&value)) {
        ObjectHandle handle = std::move(*object);
        release(handle);
        if (handle && handle.use_count() == 1 && object_pool_.size() < 64) {
            handle->children.clear();
            handle->retained.reset();
            handle->origin = nullptr;
            handle->released = false;
            handle->retain_gap = {};
            handle->arc.reset();
            handle->sync_resource.reset();
            handle->alloc_id = 0;
            handle->field_alloc_ids.clear();
            object_pool_.push_back(std::move(handle));
        }
    }
    // null, 스칼라, 불변 복사 배열은 소멸이 필요 없다.
}

void Machine::release(const ObjectHandle& object) {
    if (!object || object->released) {
        return;
    }
    std::vector<ObjectHandle> work;
    work.push_back(object);
    std::optional<Diagnostic> first_error;
    bool local_unwound = false;
    auto unwind_note = [&](const Diagnostic& error) {
        if (unwinding_ > 0) {
            halt(error);
        }
        first_error = error;
        ++unwinding_;
        local_unwound = true;
    };
    struct UnwindGuard {
        int& unwinding;
        bool& active;
        ~UnwindGuard() {
            if (active) --unwinding;
        }
    } guard{unwinding_, local_unwound};

    while (!work.empty()) {
        ObjectHandle cur = std::move(work.back());
        work.pop_back();
        if (!cur || cur->released) {
            continue;
        }
        cur->released = true;
        cur->resource.reset();
        if (cur->sync_resource) {
            Value dead_payload;
            bool has_dead = false;
            if (auto* vm_res = dynamic_cast<VmSyncResource*>(cur->sync_resource.get())) {
                has_dead = vm_res->take_on_drop(unwinding_ > 0, dead_payload);
            } else {
                cur->sync_resource->on_drop(unwinding_ > 0);
            }
            cur->sync_resource.reset();
            if (has_dead) {
                if (auto* obj = std::get_if<ObjectHandle>(&dead_payload); obj && *obj) {
                    work.push_back(std::move(*obj));
                }
            }
        }
        if (auto arc = std::exchange(cur->arc, {}); arc && arc->release() && arc->box) {
            work.push_back(std::move(arc->box));
        }
        Index destructor = none;
        if (cur->type.kind == Type::Struct) {
            destructor = cur->origin->structures.at(cur->type.shape).destructor;
        }
        if (destructor != none) {
            try {
                invoke_destructor(destructor, cur);
            } catch (const Diagnostic& error) {
                unwind_note(error);
            }
        }
        if (precision_) precision_->on_release_object(*cur);
        for (Value& field : cur->children) {
            Value child = std::exchange(field, Value{});
            if (auto* obj = std::get_if<ObjectHandle>(&child); obj && *obj) {
                work.push_back(std::move(*obj));
            }
        }
        if (cur.get() != object.get() && cur.use_count() == 1 && object_pool_.size() < 64) {
            cur->children.clear();
            cur->retained.reset();
            cur->origin = nullptr;
            cur->released = false;
            cur->retain_gap = {};
            cur->arc.reset();
            cur->sync_resource.reset();
            object_pool_.push_back(std::move(cur));
        }
    }
    if (first_error) {
        throw *first_error;
    }
}

void Machine::invoke_destructor(Index function_index, const ObjectHandle& self) {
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
    const bool keep_origin = debugger_ && debugger_->live &&
                             !debugger_->live->image()->functions.contains({fn.pos.file, fn.name});
    push_frame(*self->origin, function_index, none, keep_origin ? self->retained : nullptr);
    frames_.back().slots[0] = ObjectHandle(self); // 빌린 것이므로 owners에 절대 들어가지 않는다.
    run_frames(base);
}

void Machine::unwind_frames(std::size_t base) {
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
        pop_frame();
    }
}

bool Machine::run_fast(std::size_t base, bool stop_on_fallback) {
    constexpr std::int64_t kMin = std::numeric_limits<std::int32_t>::min();
    constexpr std::int64_t kMax = std::numeric_limits<std::int32_t>::max();
    while (frames_.size() > base) {
        Frame* frame = &frames_.back();
        const Module* image = frame->image;
        const Function* fn = frame->function;
        const FastInst* code = get_fast_code(*image, *fn).data();
        const std::size_t code_size = fn->code.size();
        Value* slots = frame->slots.data();
        Index pc = frame->pc;

        for (;;) {
            if (pc >= code_size) [[unlikely]] {
                frame->pc = pc;
                throw std::logic_error("mir::run: control fell off the end of `" + fn->name + "`");
            }
            const FastInst& fi = code[pc];
            switch (fi.op) {
            case FastOp::ConstI8:
                slots[fi.dst].emplace<std::int8_t>(static_cast<std::int8_t>(fi.imm.i64));
                ++pc;
                continue;
            case FastOp::ConstI16:
                slots[fi.dst].emplace<std::int16_t>(static_cast<std::int16_t>(fi.imm.i64));
                ++pc;
                continue;
            case FastOp::ConstI32:
                set_i32(slots[fi.dst], static_cast<std::int32_t>(fi.imm.i64));
                ++pc;
                continue;
            case FastOp::ConstU8:
                slots[fi.dst].emplace<std::uint8_t>(static_cast<std::uint8_t>(fi.imm.i64));
                ++pc;
                continue;
            case FastOp::ConstU16:
                slots[fi.dst].emplace<std::uint16_t>(static_cast<std::uint16_t>(fi.imm.i64));
                ++pc;
                continue;
            case FastOp::ConstU32:
                slots[fi.dst].emplace<std::uint32_t>(static_cast<std::uint32_t>(fi.imm.i64));
                ++pc;
                continue;
            case FastOp::ConstU64:
                slots[fi.dst].emplace<std::uint64_t>(static_cast<std::uint64_t>(fi.imm.i64));
                ++pc;
                continue;
            case FastOp::ConstI64:
                slots[fi.dst].emplace<std::int64_t>(fi.imm.i64);
                ++pc;
                continue;
            case FastOp::ConstString:
                if (auto* p = std::get_if<std::string>(&slots[fi.dst])) *p = fn->code[pc].text;
                else slots[fi.dst].emplace<std::string>(fn->code[pc].text);
                ++pc;
                continue;
            case FastOp::ConstF64:
                set_f64(slots[fi.dst], fi.imm.f64);
                ++pc;
                continue;
            case FastOp::ConstBool:
                set_bool(slots[fi.dst], fi.imm.i64 != 0);
                ++pc;
                continue;
            case FastOp::CopyScalar:
                slots[fi.dst] = slots[fi.a];
                ++pc;
                continue;
            case FastOp::AddI32: {
                const std::int64_t r = static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.a]))
                                     + static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.b]));
                if (r < kMin || r > kMax) [[unlikely]] { frame->pc = pc; i32_fail(false, '+', fn->code[pc].pos); }
                set_i32(slots[fi.dst], static_cast<std::int32_t>(r));
                ++pc;
                continue;
            }
            case FastOp::SubI32: {
                const std::int64_t r = static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.a]))
                                     - static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.b]));
                if (r < kMin || r > kMax) [[unlikely]] { frame->pc = pc; i32_fail(false, '-', fn->code[pc].pos); }
                set_i32(slots[fi.dst], static_cast<std::int32_t>(r));
                ++pc;
                continue;
            }
            case FastOp::MulI32: {
                const std::int64_t r = static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.a]))
                                     * static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.b]));
                if (r < kMin || r > kMax) [[unlikely]] { frame->pc = pc; i32_fail(false, '*', fn->code[pc].pos); }
                set_i32(slots[fi.dst], static_cast<std::int32_t>(r));
                ++pc;
                continue;
            }
            case FastOp::DivI32: {
                const std::int64_t a = *std::get_if<std::int32_t>(&slots[fi.a]);
                const std::int64_t b = *std::get_if<std::int32_t>(&slots[fi.b]);
                if (b == 0) [[unlikely]] { frame->pc = pc; i32_fail(true, '/', fn->code[pc].pos); }
                if (a == kMin && b == -1) [[unlikely]] { frame->pc = pc; i32_fail(false, '/', fn->code[pc].pos); }
                set_i32(slots[fi.dst], static_cast<std::int32_t>(a / b));
                ++pc;
                continue;
            }
            case FastOp::ModI32: {
                const std::int64_t a = *std::get_if<std::int32_t>(&slots[fi.a]);
                const std::int64_t b = *std::get_if<std::int32_t>(&slots[fi.b]);
                if (b == 0) [[unlikely]] { frame->pc = pc; i32_fail(true, '%', fn->code[pc].pos); }
                if (a == kMin && b == -1) [[unlikely]] { frame->pc = pc; i32_fail(false, '%', fn->code[pc].pos); }
                set_i32(slots[fi.dst], static_cast<std::int32_t>(a % b));
                ++pc;
                continue;
            }
            case FastOp::NegI32: {
                const std::int64_t r = -static_cast<std::int64_t>(*std::get_if<std::int32_t>(&slots[fi.a]));
                if (r < kMin || r > kMax) [[unlikely]] { frame->pc = pc; i32_fail(false, '-', fn->code[pc].pos); }
                set_i32(slots[fi.dst], static_cast<std::int32_t>(r));
                ++pc;
                continue;
            }
            case FastOp::AddF64: {
                const double r = *std::get_if<double>(&slots[fi.a]) + *std::get_if<double>(&slots[fi.b]);
                if (!std::isfinite(r)) [[unlikely]] {
                    frame->pc = pc;
                    fail("overflow", fn->code[pc].pos, "numeric overflow: the result of `+` is not a finite f64");
                }
                set_f64(slots[fi.dst], r);
                ++pc;
                continue;
            }
            case FastOp::SubF64: {
                const double r = *std::get_if<double>(&slots[fi.a]) - *std::get_if<double>(&slots[fi.b]);
                if (!std::isfinite(r)) [[unlikely]] {
                    frame->pc = pc;
                    fail("overflow", fn->code[pc].pos, "numeric overflow: the result of `-` is not a finite f64");
                }
                set_f64(slots[fi.dst], r);
                ++pc;
                continue;
            }
            case FastOp::MulF64: {
                const double r = *std::get_if<double>(&slots[fi.a]) * *std::get_if<double>(&slots[fi.b]);
                if (!std::isfinite(r)) [[unlikely]] {
                    frame->pc = pc;
                    fail("overflow", fn->code[pc].pos, "numeric overflow: the result of `*` is not a finite f64");
                }
                set_f64(slots[fi.dst], r);
                ++pc;
                continue;
            }
            case FastOp::DivF64: {
                const double b = *std::get_if<double>(&slots[fi.b]);
                if (b == 0.0) [[unlikely]] { frame->pc = pc; fail("division", fn->code[pc].pos, "division by zero"); }
                const double r = *std::get_if<double>(&slots[fi.a]) / b;
                if (!std::isfinite(r)) [[unlikely]] {
                    frame->pc = pc;
                    fail("overflow", fn->code[pc].pos, "numeric overflow: the result of `/` is not a finite f64");
                }
                set_f64(slots[fi.dst], r);
                ++pc;
                continue;
            }
            case FastOp::NegF64:
                set_f64(slots[fi.dst], -(*std::get_if<double>(&slots[fi.a])));
                ++pc;
                continue;
            case FastOp::ScaleMulF64: {
                const double r = *std::get_if<double>(&slots[fi.a]) * fi.imm.f64;
                if (!std::isfinite(r)) [[unlikely]] {
                    frame->pc = pc;
                    fail("overflow", fn->code[pc].pos, "numeric overflow: the unit conversion result is not a finite f64");
                }
                set_f64(slots[fi.dst], r);
                ++pc;
                continue;
            }
            case FastOp::LtI32:
                set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) < *std::get_if<std::int32_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::LeI32:
                set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) <= *std::get_if<std::int32_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::GtI32:
                set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) > *std::get_if<std::int32_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::GeI32:
                set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) >= *std::get_if<std::int32_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::EqI32:
                set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) == *std::get_if<std::int32_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::NeI32:
                set_bool(slots[fi.dst], *std::get_if<std::int32_t>(&slots[fi.a]) != *std::get_if<std::int32_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::LtU16:
                set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) < *std::get_if<std::uint16_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::LeU16:
                set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) <= *std::get_if<std::uint16_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::GtU16:
                set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) > *std::get_if<std::uint16_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::GeU16:
                set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) >= *std::get_if<std::uint16_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::EqU16:
                set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) == *std::get_if<std::uint16_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::NeU16:
                set_bool(slots[fi.dst], *std::get_if<std::uint16_t>(&slots[fi.a]) != *std::get_if<std::uint16_t>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::LtF64:
                set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) < *std::get_if<double>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::LeF64:
                set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) <= *std::get_if<double>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::GtF64:
                set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) > *std::get_if<double>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::GeF64:
                set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) >= *std::get_if<double>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::EqF64:
                set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) == *std::get_if<double>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::NeF64:
                set_bool(slots[fi.dst], *std::get_if<double>(&slots[fi.a]) != *std::get_if<double>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::NotBool:
                set_bool(slots[fi.dst], !(*std::get_if<bool>(&slots[fi.a])));
                ++pc; continue;
            case FastOp::EqBool:
                set_bool(slots[fi.dst], *std::get_if<bool>(&slots[fi.a]) == *std::get_if<bool>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::NeBool:
                set_bool(slots[fi.dst], *std::get_if<bool>(&slots[fi.a]) != *std::get_if<bool>(&slots[fi.b]));
                ++pc; continue;
            case FastOp::TextParseIntOk: {
                const bool ok = salus::text_parse_int_ok(*std::get_if<std::string>(&slots[fi.a]),
                                                         static_cast<std::int32_t>(fi.imm.i64));
                set_bool(slots[fi.dst], ok);
                ++pc; continue;
            }
            case FastOp::TextParseIntValue: {
                const std::int64_t val = salus::text_parse_int_value(*std::get_if<std::string>(&slots[fi.a]),
                                                                     static_cast<std::int32_t>(fi.imm.i64));
                switch (fi.imm.i64) {
                case 0: slots[fi.dst].emplace<std::uint8_t>(static_cast<std::uint8_t>(val)); break;
                case 1: slots[fi.dst].emplace<std::uint16_t>(static_cast<std::uint16_t>(val)); break;
                case 2: slots[fi.dst].emplace<std::uint32_t>(static_cast<std::uint32_t>(val)); break;
                case 3: set_i32(slots[fi.dst], static_cast<std::int32_t>(val)); break;
                case 4: slots[fi.dst].emplace<std::int64_t>(val); break;
                case 5: slots[fi.dst].emplace<float>(std::bit_cast<float>(static_cast<std::uint32_t>(val))); break;
                case 6: slots[fi.dst].emplace<std::int8_t>(static_cast<std::int8_t>(val)); break;
                case 7: slots[fi.dst].emplace<std::int16_t>(static_cast<std::int16_t>(val)); break;
                default: break;
                }
                ++pc; continue;
            }
            case FastOp::FieldRead: {
                const auto& obj = *std::get_if<ObjectHandle>(&slots[fi.a]);
                slots[fi.dst] = obj->children[fi.b];
                ++pc; continue;
            }
            case FastOp::GuardCheck:
                if (*std::get_if<bool>(&slots[fi.a])) [[likely]] {
                    ++pc; continue;
                }
                frame->pc = pc;
                if (stop_on_fallback) return false;
                step();
                break;
            case FastOp::BranchBool:
                pc = *std::get_if<bool>(&slots[fi.a]) ? fi.b : fi.dst;
                continue;
            case FastOp::Jump:
                pc = fi.dst;
                continue;
            case FastOp::RangeHasNext: {
                const auto& range = *std::get_if<I32Range>(&slots[fi.a]);
                set_bool(slots[fi.dst], range.first < range.past);
                ++pc; continue;
            }
            case FastOp::RangeTake: {
                auto& range = *std::get_if<I32Range>(&slots[fi.a]);
                set_i32(slots[fi.dst], static_cast<std::int32_t>(range.first++));
                ++pc; continue;
            }
            case FastOp::CallSimple: {
                const int limit = in_destructor_ > 0 ? destructor_call_limit : call_limit;
                const Index target = static_cast<Index>(fi.imm.i64);
                if (frames_.size() >= static_cast<std::size_t>(limit)) [[unlikely]] {
                    frame->pc = pc;
                    fail("recursion", fn->code[pc].pos,
                         "recursion limit of " + std::to_string(limit) + " nested calls exceeded in `" +
                             image->functions[target].name + "`");
                }
                Value arg0, arg1;
                if (fi.argc >= 1) arg0 = slots[fi.a];
                if (fi.argc >= 2) arg1 = slots[fi.b];
                frame->pc = pc + 1;
                push_frame(*image, target, fi.dst, nullptr);
                Frame& callee_frame = frames_.back();
                if (fi.argc >= 1) callee_frame.slots[0] = std::move(arg0);
                if (fi.argc >= 2) callee_frame.slots[1] = std::move(arg1);
                break;
            }
            case FastOp::ReturnSimple: {
                if (frames_.size() == 1 && repl_outputs_ != nullptr) {
                    frame->pc = pc;
                    if (stop_on_fallback) return false;
                    step();
                    break;
                }
                Value ret = fi.argc ? std::move(slots[fi.a]) : Value{};
                const Index result_slot = frame->result_slot;
                pop_frame();
                if (frames_.empty()) {
                    final_result_ = std::move(ret);
                    return true;
                }
                if (result_slot != none) frames_.back().slots[result_slot] = std::move(ret);
                break;
            }
            case FastOp::Fallback:
                frame->pc = pc;
                if (stop_on_fallback) return false;
                step();
                break;
            }
            break; // reload frame pointers after CallSimple / ReturnSimple / Fallback
        }
    }
    return true;
}

void Machine::run_frames(std::size_t base) {
    try {
        if (!hits_ && !debugger_ && !precision_) {
            run_fast(base);
        } else {
            while (frames_.size() > base) {
                step();
            }
        }
    } catch (const Diagnostic& d) {
        if (unwinding_ > 0) {
            halt(d);
        }
        unwind_frames(base);
        throw;
    }
}

[[noreturn]] void Machine::i32_fail(bool zero, char op, Position pos) {
    hit(zero ? "panic.integer-div-zero" : "panic.integer-overflow", pos);
    out_.flush();
    if (unwinding_ == 0 && panic_notifier_) {
        auto notifier = std::move(panic_notifier_);
        panic_notifier_ = {};
        notifier();
    }
    panic(zero ? "division" : "overflow", pos);
    if (zero) throw Diagnostic{pos, "E_RUNTIME", "i32 division by zero"};
    throw Diagnostic{pos, "E_RUNTIME", std::string("i32 overflow in `") + op + "`"};
}

std::int32_t Machine::checked_i32(char op, std::int32_t left, std::int32_t right, Position pos) {
    constexpr std::int64_t kMin = std::numeric_limits<std::int32_t>::min();
    constexpr std::int64_t kMax = std::numeric_limits<std::int32_t>::max();
    const std::int64_t a = left;
    const std::int64_t b = right;
    std::int64_t result = 0;
    switch (op) {
    case '+': result = a + b; break;
    case '-': result = a - b; break;
    case '*': result = a * b; break;
    case '/':
        if (b == 0) i32_fail(true, op, pos);
        result = a / b;
        break;
    case '%':
        if (b == 0) i32_fail(true, op, pos);
        if (a == kMin && b == -1) i32_fail(false, op, pos);
        result = a % b;
        break;
    default:
        throw std::logic_error(std::string("eval_i32: unsupported operator '") + op + "'");
    }
    if (result < kMin || result > kMax) i32_fail(false, op, pos);
    return static_cast<std::int32_t>(result);
}

[[noreturn]] void Machine::integer_diag_fail(const Diagnostic& d, const char* hit_point, const char* panic_kind,
                                      Position pos) {
    hit(hit_point, pos);
    out_.flush();
    if (unwinding_ == 0 && panic_notifier_) {
        auto notifier = std::move(panic_notifier_);
        panic_notifier_ = {};
        notifier();
    }
    panic(panic_kind, pos);
    throw d;
}

std::int64_t Machine::checked_i64(char op, std::int64_t left, std::int64_t right, Position pos) {
    try {
        return eval_i64(op, left, right, pos);
    } catch (const Diagnostic& d) {
        const bool zero = d.message.find("division") != std::string::npos;
        integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                          zero ? "division" : "overflow", pos);
    }
}

std::uint32_t Machine::checked_u32(char op, std::uint32_t left, std::uint32_t right, Position pos) {
    try {
        return eval_u32(op, left, right, pos);
    } catch (const Diagnostic& d) {
        const bool zero = d.message.find("division") != std::string::npos;
        integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                          zero ? "division" : "overflow", pos);
    }
}

std::int8_t Machine::checked_i8(char op, std::int8_t left, std::int8_t right, Position pos) {
    try {
        return eval_i8(op, left, right, pos);
    } catch (const Diagnostic& d) {
        const bool zero = d.message.find("division") != std::string::npos;
        integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                          zero ? "division" : "overflow", pos);
    }
}

std::int16_t Machine::checked_i16(char op, std::int16_t left, std::int16_t right, Position pos) {
    try {
        return eval_i16(op, left, right, pos);
    } catch (const Diagnostic& d) {
        const bool zero = d.message.find("division") != std::string::npos;
        integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                          zero ? "division" : "overflow", pos);
    }
}

std::uint64_t Machine::checked_u64(char op, std::uint64_t left, std::uint64_t right, Position pos) {
    try {
        return eval_u64(op, left, right, pos);
    } catch (const Diagnostic& d) {
        const bool zero = d.message.find("division") != std::string::npos;
        integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                          zero ? "division" : "overflow", pos);
    }
}

std::uint64_t Machine::checked_usize(char op, std::uint64_t left, std::uint64_t right, Position pos) {
    try {
        return eval_usize(op, left, right, pos);
    } catch (const Diagnostic& d) {
        const bool zero = d.message.find("division") != std::string::npos;
        integer_diag_fail(d, zero ? "panic.integer-div-zero" : "panic.integer-overflow",
                          zero ? "division" : "overflow", pos);
    }
}

Value Machine::checked_bit(std::string_view op, Type lhs_type, const Value& left, const Value& right, Position pos) {
    try {
        if (const auto* a = std::get_if<std::int8_t>(&left))
            return eval_i8_bit(op, *a, as<std::int8_t>(right), pos);
        if (const auto* a = std::get_if<std::int16_t>(&left))
            return eval_i16_bit(op, *a, as<std::int16_t>(right), pos);
        if (const auto* a = std::get_if<std::int32_t>(&left))
            return eval_i32_bit(op, *a, as<std::int32_t>(right), pos);
        if (const auto* a = std::get_if<std::int64_t>(&left))
            return eval_i64_bit(op, *a, as<std::int64_t>(right), pos);
        if (const auto* a = std::get_if<std::uint8_t>(&left))
            return eval_u8_bit(op, *a, as<std::uint8_t>(right), pos);
        if (const auto* a = std::get_if<std::uint16_t>(&left))
            return eval_u16_bit(op, *a, as<std::uint16_t>(right), pos);
        if (const auto* a = std::get_if<std::uint32_t>(&left))
            return eval_u32_bit(op, *a, as<std::uint32_t>(right), pos);
        if (const auto* a = std::get_if<std::uint64_t>(&left)) {
            return lhs_type == Type::USize ? eval_usize_bit(op, *a, as<std::uint64_t>(right), pos)
                                           : eval_u64_bit(op, *a, as<std::uint64_t>(right), pos);
        }
    } catch (const Diagnostic& d) {
        integer_diag_fail(d, "panic.integer-overflow", "overflow", pos);
    }
    throw std::logic_error("mir::run: bitwise op requires integer operands");
}

Value Machine::unary(const Instruction& inst, const Value& operand) {
    if (inst.text == "!") {
        return !as<bool>(operand);
    }
    if (inst.text == "~") {
        if (const auto* i8 = std::get_if<std::int8_t>(&operand)) return static_cast<std::int8_t>(~*i8);
        if (const auto* i16 = std::get_if<std::int16_t>(&operand)) return static_cast<std::int16_t>(~*i16);
        if (const auto* i = std::get_if<std::int32_t>(&operand)) return ~*i;
        if (const auto* i64 = std::get_if<std::int64_t>(&operand)) return ~*i64;
        if (const auto* u8 = std::get_if<std::uint8_t>(&operand)) return static_cast<std::uint8_t>(~*u8);
        if (const auto* u16 = std::get_if<std::uint16_t>(&operand)) return static_cast<std::uint16_t>(~*u16);
        if (const auto* u = std::get_if<std::uint32_t>(&operand)) return ~*u;
        if (const auto* u64 = std::get_if<std::uint64_t>(&operand)) return ~*u64;
        throw std::logic_error("mir::run: unary ~ on unsupported operand");
    }
    if (inst.text == "+") {
        if (std::holds_alternative<std::int8_t>(operand) || std::holds_alternative<std::int16_t>(operand) ||
            std::holds_alternative<std::int32_t>(operand) || std::holds_alternative<std::int64_t>(operand) ||
            std::holds_alternative<double>(operand) || std::holds_alternative<float>(operand)) {
            return operand;
        }
        throw std::logic_error("mir::run: unary + on non-numeric operand");
    }
    if (inst.text == "-") {
        if (const auto* i8 = std::get_if<std::int8_t>(&operand)) {
            return checked_i8('-', 0, *i8, inst.pos);
        }
        if (const auto* i16 = std::get_if<std::int16_t>(&operand)) {
            return checked_i16('-', 0, *i16, inst.pos);
        }
        if (const auto* i = std::get_if<std::int32_t>(&operand)) {
            return checked_i32('-', 0, *i, inst.pos);
        }
        if (const auto* i64 = std::get_if<std::int64_t>(&operand)) {
            return checked_i64('-', 0, *i64, inst.pos);
        }
        if (const auto* f32 = std::get_if<float>(&operand)) return -*f32;
        return -as<double>(operand);
    }
    throw std::logic_error("mir::run: unsupported unary operator " + inst.text);
}

std::int64_t Machine::integer_value(const Value& value) {
    if (const auto* wide = std::get_if<std::int64_t>(&value)) return *wide;
    if (const auto* u64 = std::get_if<std::uint64_t>(&value)) return static_cast<std::int64_t>(*u64);
    if (const auto* i8 = std::get_if<std::int8_t>(&value)) return *i8;
    if (const auto* i16 = std::get_if<std::int16_t>(&value)) return *i16;
    if (const auto* small = std::get_if<std::uint8_t>(&value)) return *small;
    if (const auto* large = std::get_if<std::uint16_t>(&value)) return *large;
    if (const auto* word = std::get_if<std::uint32_t>(&value)) return *word;
    return as<std::int32_t>(value);
}

Value Machine::integer_slot(Type type, std::int64_t value) {
    if (type == Type::I64) return value;
    if (type == Type::RawPtr) return RawPtrValue{reinterpret_cast<void*>(static_cast<std::uintptr_t>(value))};
    if (type == Type::I8) return static_cast<std::int8_t>(value);
    if (type == Type::I16) return static_cast<std::int16_t>(value);
    if (type == Type::U64 || type == Type::USize) return static_cast<std::uint64_t>(value);
    if (type == Type::U8) return static_cast<std::uint8_t>(value);
    if (type == Type::U16) return static_cast<std::uint16_t>(value);
    if (type == Type::U32 || type == Type::Char) return static_cast<std::uint32_t>(value);
    return static_cast<std::int32_t>(value);
}

bool Machine::is_arithmetic(std::string_view op) {
    if (op.size() != 1) return false;
    const char c = op[0];
    return c == '+' || c == '-' || c == '*' || c == '/' || c == '%';
}

Value Machine::binary(const Instruction& inst, Type lhs_type, const Value& left, const Value& right) {
    const std::string& op = inst.text;
    if (is_arithmetic(op)) {
        hit("mir.arithmetic", inst.pos);
        const char c = op.front();
        if (const auto* a = std::get_if<std::int8_t>(&left)) {
            return checked_i8(c, *a, as<std::int8_t>(right), inst.pos);
        }
        if (const auto* a = std::get_if<std::int16_t>(&left)) {
            return checked_i16(c, *a, as<std::int16_t>(right), inst.pos);
        }
        if (const auto* a = std::get_if<std::int32_t>(&left)) {
            return checked_i32(c, *a, as<std::int32_t>(right), inst.pos);
        }
        if (const auto* a = std::get_if<std::int64_t>(&left)) {
            return checked_i64(c, *a, as<std::int64_t>(right), inst.pos);
        }
        if (const auto* a = std::get_if<std::uint32_t>(&left)) {
            return checked_u32(c, *a, as<std::uint32_t>(right), inst.pos);
        }
        if (const auto* a = std::get_if<std::uint64_t>(&left)) {
            return lhs_type == Type::USize ? checked_usize(c, *a, as<std::uint64_t>(right), inst.pos)
                                           : checked_u64(c, *a, as<std::uint64_t>(right), inst.pos);
        }
        // 검사기는 `%`를 정수(i32/i64/u32)에만 허용한다. 실수 나머지는 잘못된 MIR이다.
        if (c == '%') throw std::logic_error("mir::run: `%` requires integer operands");
        if (const auto* a = std::get_if<float>(&left)) {
            const auto b = as<float>(right);
            if (c == '/' && inst.integer == 1) {
                if (b == 0.0f) return std::numeric_limits<float>::quiet_NaN();
                return float32_arithmetic('/', *a, b);
            }
            if (c == '/' && b == 0.0f) fail("division", inst.pos, "division by zero");
            const auto result = float32_arithmetic(c, *a, b);
            if (!std::isfinite(result))
                fail("overflow", inst.pos, "numeric overflow: the result of `" + op + "` is not a finite f32");
            return result;
        }
        const double a = as<double>(left);
        const double b = as<double>(right);
        if (c == '/' && inst.integer == 1) {
            if (b == 0.0) return std::numeric_limits<double>::quiet_NaN();
            return a / b;
        }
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
    if (is_bitwise_op(op)) {
        return checked_bit(op, lhs_type, left, right, inst.pos);
    }
    if (!salus::is_comparison(op)) {
        throw std::logic_error("mir::run: unsupported binary operator " + op);
    }
    return std::visit(
        [&](const auto& a) -> Value {
            using T = std::decay_t<decltype(a)>;
            if constexpr (std::is_integral_v<T> || std::is_floating_point_v<T> || std::is_same_v<T, std::string>) {
                return compare<T>(op, a, as<T>(right));
            } else if constexpr (std::is_same_v<T, FnRefValue> || std::is_same_v<T, RawPtrValue>) {
                if (op == "==") return a == as<T>(right);
                if (op == "!=") return a != as<T>(right);
                throw std::logic_error("mir::run: operands only support == and !=");
            } else {
                throw std::logic_error("mir::run: operands cannot be compared");
            }
        },
        left);
}

void Machine::display(const Module& module, std::string& text, Type type, std::string_view unit, const Value& value) {
    if (!unit.empty() && type != Type::F64 && type != Type::F32 && type != Type::I32 && type != Type::I64)
        throw std::logic_error("mir::run: unit suffix on a non-quantity display");
    switch (type.kind) {
    case Type::I8: case Type::I16: case Type::I32: case Type::I64:
        text += std::to_string(integer_value(value));
        if (!unit.empty()) { text += ' '; text += unit; }
        return;
    case Type::U8: case Type::U16: case Type::U32: text += std::to_string(integer_value(value)); return;
    case Type::U64: case Type::USize: text += std::to_string(as<std::uint64_t>(value)); return;
    case Type::Char: text += salus::encode_utf8_scalar(as<std::uint32_t>(value)); return;
    case Type::Range: text += as<I32Range>(value).text(); return;
    case Type::Bool: text += as<bool>(value) ? "true" : "false"; return;
    case Type::Text: text += as<std::string>(value); return;
    case Type::F64: case Type::F32:
        text += type == Type::F32 ? salus::format_float32(as<float>(value)) : salus::format_number(as<double>(value));
        if (!unit.empty()) {
            text += ' ';
            text += unit;
        }
        return;
    case Type::PointRas:
    case Type::PointLps:
    case Type::PointSpace:
        text += salus::format_point(module.spatial_label(type), as<Point>(value));
        return;
    case Type::AffineRasLps:
    case Type::AffineLpsRas:
        (void)as<Affine>(value);
        text += spatial_label(type);
        return;
    default: throw std::logic_error("mir::run: value cannot be displayed");
    }
}

void Machine::print(const Frame& frame, const Instruction& inst, const Value& value) {
    if (precision_) {
        precision_->warn_if_tainted_sink(precision_->get_slot_taint(frame.precise_frame_id, inst.args.at(0)),
                                         "io::println", inst.pos, audit_);
        if (precision_->suppress_output()) return;
    }
    const Type slot_type = frame.function->slots.at(inst.args.at(0));
    if (mask_output_) {
        if (slot_type == Type::Text || slot_type == Type::Phi || slot_type == Type::PatientId) {
            out_ << "<masked>\n";
            return;
        }
        if (slot_type == Type::Char) {
            out_ << salus::format_char_literal(as<std::uint32_t>(value)) << '\n';
            return;
        }
    }
    std::string line;
    display(*frame.image, line, slot_type, inst.text, value);
    out_ << line << '\n';
}

void Machine::format(Frame& frame, const Instruction& inst) {
    if (inst.format_units.size() != inst.args.size()) {
        throw std::logic_error("mir::run: format units do not match its operands");
    }
    const auto taint = precision_ ? precision_->any_arg_taint(frame, inst) : std::nullopt;
    std::string text;
    for (std::size_t i = 0; i < inst.args.size(); ++i) {
        display(*frame.image, text, frame.function->slots.at(inst.args[i]), inst.format_units[i], arg(frame, inst, i));
    }
    store(frame, inst.dst, std::move(text));
    propagate_slot_taint(frame, inst.dst, taint);
}

const ArrayShape& Machine::array_shape(const Frame& frame, Index slot) const {
    const Type type = frame.function->slots.at(slot);
    if (type.kind != Type::Array) {
        throw std::logic_error("mir::run: expected an array slot");
    }
    return frame.image->arrays.at(type.shape);
}

void Machine::make_object(Frame& frame, const Instruction& inst, std::size_t count) {
    ObjectHandle object;
    if (!object_pool_.empty()) {
        object = std::move(object_pool_.back());
        object_pool_.pop_back();
    } else {
        object = std::make_shared<Object>();
    }
    object->origin = frame.image;
    object->retained = frame.retained;
    object->type = frame.function->slots.at(inst.dst);
    object->created = inst.pos;
    object->alloc_id = 0;
    object->field_alloc_ids.clear();
    object->children.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        object->children.push_back(operand(frame, inst, i));
    }
    if (precision_) {
        precision_->ensure_object_allocs(*object);
        for (std::size_t i = 0; i < count && i < inst.args.size() && i < object->field_alloc_ids.size(); ++i) {
            if (auto t = precision_->get_slot_taint(frame.precise_frame_id, inst.args[i])) {
                precision_->set_alloc_taint(object->field_alloc_ids[i], *t);
            }
        }
    }
    store(frame, inst.dst, std::move(object));
}

void Machine::make_array(Frame& frame, const Instruction& inst) {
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
        // 길이가 0인 반복은 초기화 값을 문장 정리에 맡긴다.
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
    if (precision_) {
        precision_->ensure_array_alloc(*array, shape.element, static_cast<std::size_t>(shape.length));
        if (auto t = precision_->any_arg_taint(frame, inst)) {
            precision_->set_alloc_taint(array->alloc_id, *t);
        }
    }
    store(frame, inst.dst, ArrayHandle(std::move(array)));
}

void Machine::index_array(Frame& frame, const Instruction& inst) {
    Value receiver_storage;
    const Type raw_slot_t = frame.function->slots.at(inst.args[0]);
    const bool from_ref = raw_slot_t.kind == Type::Ref;
    const Value* receiver_ptr = &arg(frame, inst, 0);
    const Type arr_type = from_ref ? frame.image->refs.at(raw_slot_t.shape).element : raw_slot_t;
    if (from_ref) {
        const auto& rp = as<RawPtrValue>(*receiver_ptr);
        check_precise_access(rp, false, std::nullopt, 1, inst.pos);
        receiver_storage = *static_cast<Value*>(rp.cell);
        receiver_ptr = &receiver_storage;
    }
    const Value& receiver = *receiver_ptr;
    const std::int32_t index = as<std::int32_t>(arg(frame, inst, 1));
    const auto& shape = frame.image->arrays.at(arr_type.shape);
    if (index < 0 || index >= shape.length) {
        hit("panic.index", inst.pos);
        fail("bounds", inst.pos, "array index out of bounds");
    }
    if (const auto* object = std::get_if<ObjectHandle>(&receiver)) {
        const auto idx_u = static_cast<std::size_t>(index);
        const auto taint = (precision_ && idx_u < (*object)->field_alloc_ids.size())
                               ? precision_->get_alloc_taint((*object)->field_alloc_ids[idx_u])
                               : std::nullopt;
        auto& cell = (*object)->children.at(idx_u);
        Value element = inst.op == Op::TakeElement ? std::exchange(cell, Value{}) : cell;
        store(frame, inst.dst, std::move(element));
        propagate_slot_taint(frame, inst.dst, taint);
        return;
    }
    if (inst.op == Op::TakeElement) throw std::logic_error("mir::run: taking a Copy array element");
    const auto& array = as<ArrayHandle>(receiver);
    const auto taint = precision_ ? precision_->get_alloc_taint(array->alloc_id) : std::nullopt;
    const auto physical = array->elements.size() == 1 ? 0 : static_cast<std::size_t>(index);
    Value element = array->elements.at(physical);
    store(frame, inst.dst, std::move(element));
    propagate_slot_taint(frame, inst.dst, taint);
}

void Machine::array_set(Frame& frame, const Instruction& inst) {
    const Value& receiver = arg(frame, inst, 0);
    const std::int32_t index = as<std::int32_t>(arg(frame, inst, 1));
    const auto& shape = array_shape(frame, inst.args[0]);
    if (index < 0 || index >= shape.length) {
        hit("panic.index", inst.pos);
        fail("bounds", inst.pos, "array index out of bounds");
    }
    if (const auto* object = std::get_if<ObjectHandle>(&receiver)) {
        const auto idx_u = static_cast<std::size_t>(index);
        const auto taint = precision_ ? precision_->get_slot_taint(frame.precise_frame_id, inst.args[2]) : std::nullopt;
        Value value = operand(frame, inst, 2);
        hit("mir.bind", inst.pos);
        if (precision_ && idx_u < (*object)->field_alloc_ids.size()) {
            precision_->on_owner_write((*object)->field_alloc_ids[idx_u]);
            if (taint) precision_->set_alloc_taint((*object)->field_alloc_ids[idx_u], *taint);
            else precision_->clear_alloc_taint((*object)->field_alloc_ids[idx_u]);
        }
        drop_value(std::exchange((*object)->children.at(idx_u), std::move(value)));
        return;
    }
    const auto& src = as<ArrayHandle>(receiver);
    const auto length = static_cast<std::size_t>(shape.length);
    const auto taint = precision_ ? precision_->get_slot_taint(frame.precise_frame_id, inst.args[2]) : std::nullopt;
    const auto prev_taint = precision_ ? precision_->get_alloc_taint(src->alloc_id) : std::nullopt;
    Value value = operand(frame, inst, 2);
    hit("mir.bind", inst.pos);
    if (inst.dst == inst.args[0] && src.use_count() == 1 && src->elements.size() == length) {
        if (precision_) {
            precision_->on_owner_write(src->alloc_id);
            if (taint) precision_->set_alloc_taint(src->alloc_id, *taint);
        }
        src->elements.at(static_cast<std::size_t>(index)) = std::move(value);
        return;
    }
    auto cloned = std::make_shared<ArrayValue>();
    if (src->elements.size() == 1) cloned->elements.assign(length, src->elements.front());
    else cloned->elements = src->elements;
    cloned->elements.at(static_cast<std::size_t>(index)) = std::move(value);
    if (precision_) {
        precision_->ensure_array_alloc(*cloned, shape.element, length);
        if (taint) precision_->set_alloc_taint(cloned->alloc_id, *taint);
        else if (prev_taint) precision_->set_alloc_taint(cloned->alloc_id, *prev_taint);
    }
    store(frame, inst.dst, ArrayHandle(std::move(cloned)));
}

void Machine::make_struct(Frame& frame, const Instruction& inst) {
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

Object& Machine::struct_operand(const Frame& frame, const Instruction& inst) {
    const Value& raw = arg(frame, inst, 0);
    const bool is_ref = frame.function->slots.at(inst.args[0]).kind == Type::Ref;
    if (is_ref) {
        check_precise_access(as<RawPtrValue>(raw), false, std::nullopt, 1, inst.pos);
    }
    const ObjectHandle& object = is_ref
        ? as<ObjectHandle>(*static_cast<Value*>(as<RawPtrValue>(raw).cell))
        : as<ObjectHandle>(raw);
    if (!object || object->type.kind != Type::Struct) {
        throw std::logic_error("mir::run: field access on a non-struct value");
    }
    if (inst.target >= object->children.size()) {
        throw std::logic_error("mir::run: field index out of range");
    }
    return *object;
}

void Machine::field(Frame& frame, const Instruction& inst) {
    Object& object = struct_operand(frame, inst);
    const auto taint = (precision_ && inst.target < object.field_alloc_ids.size())
                           ? precision_->get_alloc_taint(object.field_alloc_ids[inst.target])
                           : std::nullopt;
    // 이동 전용 필드는 빌리고(공유 핸들), 복사 필드는 복사한다.
    Value value = object.children[inst.target];
    store(frame, inst.dst, std::move(value));
    propagate_slot_taint(frame, inst.dst, taint);
}

void Machine::take_field(Frame& frame, const Instruction& inst) {
    Object& object = struct_operand(frame, inst);
    const auto taint = (precision_ && inst.target < object.field_alloc_ids.size())
                           ? precision_->get_alloc_taint(object.field_alloc_ids[inst.target])
                           : std::nullopt;
    Value value = std::exchange(object.children[inst.target], Value{});
    store(frame, inst.dst, std::move(value));
    propagate_slot_taint(frame, inst.dst, taint);
}

Value Machine::clone_copy_value(const Value& v) {
    if (const auto* obj_ptr = std::get_if<ObjectHandle>(&v)) {
        const ObjectHandle& src = *obj_ptr;
        if (!src) return v;
        auto cloned = std::make_shared<Object>();
        cloned->origin = src->origin;
        cloned->retained = src->retained;
        cloned->type = src->type;
        cloned->created = src->created;
        cloned->children.reserve(src->children.size());
        for (const Value& child : src->children) cloned->children.push_back(clone_copy_value(child));
        return Value{std::move(cloned)};
    }
    if (const auto* arr_ptr = std::get_if<ArrayHandle>(&v)) {
        const ArrayHandle& src = *arr_ptr;
        if (!src) return v;
        auto cloned = std::make_shared<ArrayValue>();
        cloned->elements.reserve(src->elements.size());
        for (const Value& elem : src->elements) cloned->elements.push_back(clone_copy_value(elem));
        return Value{std::move(cloned)};
    }
    return v;
}

void Machine::guard(const Instruction& inst, const Frame& frame) {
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
    if (inst.text == "bounded") {
        hit("panic.bounded", inst.pos);
        fail("bounded", inst.pos, "bounded loop exceeded iteration limit " + std::to_string(inst.integer));
    }
    throw std::logic_error("mir::run: unknown guard kind " + inst.text);
}

void Machine::spawn(Frame&, const Instruction&) {
    throw std::logic_error("mir::run: spawn executed outside cooperative task");
}

int Machine::run_entry() {
    Value value = run_task(module_.entry, {});
    if (cancellation_) return 0;
    if (module_.result_main) {
        const auto tag = std::get<std::int32_t>(std::get<ObjectHandle>(value)->children.front());
        drop_value(std::move(value));
        return tag;
    }
    return module_.entry_kind() == EntryKind::I32 ? std::get<std::int32_t>(value) : 0;
}


} // namespace vm_detail

using namespace vm_detail;

EntryOutcome run(const Module& module, std::ostream& out, std::ostream& audit,
         std::ostream* hits, const RunOptions& options, Debugger* debugger) {
    verify_entry_or_throw(module);
    const auto& entry = module.functions.at(module.entry);
    if (module.live_io && ((options.tape && !options.precise_timeline) || options.choices || (debugger && !options.precise)))
        throw Diagnostic{entry.pos, "E_RUNTIME", "binary I/O is unavailable in recording, replay, debugging or schedule exploration"};
    int value;
    try {
        if (module.tasks || options.choices || options.input || (debugger && debugger->live)) {
            coop::TaskHit observe;
            // 스케줄러가 고른 대기자·타이머·취소·원자 연산의 위치는 그 연산의 원래 파일을 유지한다.
            if (hits) observe = [&](const char* name, Position pos) { write_hit(module, out, *hits, name, pos); };
            MirTaskSession session(module, options, std::move(observe), out, audit, hits, debugger,
                                   options.before_input ? &options.before_input : nullptr);
            value = session.scheduler.run(
                run_mir_task(&session, &module, module.entry, {}, nullptr, nullptr, nullptr, false, true),
                entry.pos);
        } else {
            Machine machine(module, out, audit, hits, debugger,
                            options.before_input ? &options.before_input : nullptr,
                            {}, nullptr, options.debug_show_strings, options.precise,
                            static_cast<PrecisionTimeline*>(options.precise_timeline.get()));
            value = machine.run_entry();
        }
    } catch (const coop::Halt& halted) {
        throw halted.diagnostic;
    }
    out.flush();
    const EntryOutcome outcome{module.entry_kind(), value};
    report_entry_outcome(outcome, audit, options.result_trace);
    return outcome;
}

} // namespace salus::mir
