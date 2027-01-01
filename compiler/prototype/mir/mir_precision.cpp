#include "mir_precision.hpp"
#include "mir_vm_internal.hpp"

#include <algorithm>

namespace salus::mir::vm_detail {

// --- PrecisionTimeline -------------------------------------------------------

std::uint64_t PrecisionTimeline::advance_step() noexcept {
    ++current_step_;
    if (!frozen_boundary_step_.has_value() && current_step_ > max_recorded_step_) {
        max_recorded_step_ = current_step_;
    }
    return current_step_;
}

void PrecisionTimeline::begin_rewind(std::uint64_t target_step) noexcept {
    if (!frozen_boundary_step_.has_value()) {
        finalize_forward_tape();
        frozen_boundary_step_ = max_recorded_step_;
    }
    current_step_ = 0;
    fast_forward_target_ = target_step;
    live_io_cursor_ = 0;
    audit_cursor_ = 0;
    stdin_cursor_ = 0;
    active_tape_.emplace(recorded_tape_events_);
}

void PrecisionTimeline::mark_irreversible_effect() noexcept {
    if (!frozen_boundary_step_.has_value() && current_step_ > irreversible_barrier_step_) {
        irreversible_barrier_step_ = current_step_;
    }
}

namespace {

constexpr std::uint64_t op_bit(live_io::Op op) noexcept {
    return std::uint64_t{1} << static_cast<unsigned>(op);
}

constexpr std::uint64_t kIrreversibleLiveIoMask =
    op_bit(live_io::Op::Listen) | op_bit(live_io::Op::ListenAddr) | op_bit(live_io::Op::Accept) |
    op_bit(live_io::Op::Connect) | op_bit(live_io::Op::TryConnect) | op_bit(live_io::Op::ConnectAddr) |
    op_bit(live_io::Op::TryConnectAddr) | op_bit(live_io::Op::Read) | op_bit(live_io::Op::Write) |
    op_bit(live_io::Op::TermOpen) | op_bit(live_io::Op::TermReadEvent);

constexpr std::uint64_t kRecordableLiveIoMask =
    op_bit(live_io::Op::FileRead) | op_bit(live_io::Op::FilePublishNew) | op_bit(live_io::Op::FileWrite) |
    op_bit(live_io::Op::FileAppend) | op_bit(live_io::Op::FileExists) | op_bit(live_io::Op::FileSize) |
    op_bit(live_io::Op::FileRemove) | op_bit(live_io::Op::FsMkdirAll) | op_bit(live_io::Op::FsListDir) |
    op_bit(live_io::Op::EnvArgCount) | op_bit(live_io::Op::EnvArg) | op_bit(live_io::Op::EnvHas) |
    op_bit(live_io::Op::EnvGet) | op_bit(live_io::Op::IoEprintln) | op_bit(live_io::Op::TimeNowUnixMs) |
    op_bit(live_io::Op::TimeMonotonicMs) | op_bit(live_io::Op::TermIsTty) | op_bit(live_io::Op::TermCols) |
    op_bit(live_io::Op::TermRows) | op_bit(live_io::Op::TermWrite);

} // namespace

bool PrecisionTimeline::is_stateful_irreversible_live_io(live_io::Op op) noexcept {
    const auto idx = static_cast<unsigned>(op);
    return idx < 64u && (kIrreversibleLiveIoMask & (std::uint64_t{1} << idx)) != 0;
}

bool PrecisionTimeline::is_recordable_external_live_io(live_io::Op op) noexcept {
    const auto idx = static_cast<unsigned>(op);
    return idx < 64u && (kRecordableLiveIoMask & (std::uint64_t{1} << idx)) != 0;
}

RecordedLiveIoEffect PrecisionTimeline::next_recorded_live_io() {
    return live_io_log_.at(live_io_cursor_++);
}

void PrecisionTimeline::record_live_io(RecordedLiveIoEffect effect) {
    if (!frozen_boundary_step_.has_value()) {
        live_io_log_.push_back(std::move(effect));
    }
}

RecordedAuditEffect PrecisionTimeline::next_recorded_audit() {
    return audit_log_.at(audit_cursor_++);
}

void PrecisionTimeline::record_audit(RecordedAuditEffect effect) {
    if (!frozen_boundary_step_.has_value()) {
        audit_log_.push_back(std::move(effect));
    }
}

RecordedStdinEffect PrecisionTimeline::next_recorded_stdin() {
    return stdin_log_.at(stdin_cursor_++);
}

void PrecisionTimeline::record_stdin(RecordedStdinEffect effect) {
    if (!frozen_boundary_step_.has_value()) {
        stdin_log_.push_back(std::move(effect));
    }
}

coop::ScheduleTape* PrecisionTimeline::active_tape() {
    if (!active_tape_.has_value()) {
        active_tape_.emplace();
    }
    return &*active_tape_;
}

void PrecisionTimeline::finalize_forward_tape() {
    if (active_tape_.has_value() && !tape_recorded_) {
        recorded_tape_events_ = std::move(*active_tape_).take_events();
        tape_recorded_ = true;
    }
}

// --- PrecisionState ----------------------------------------------------------

std::uint64_t PrecisionState::create_alloc(Type elem_type, std::size_t extent) {
    const std::uint64_t id = next_alloc_id_++;
    const std::uint64_t root_tag = next_tag_++;
    AllocInfo info;
    info.alive = true;
    info.elem_type = elem_type;
    info.extent = extent;
    info.stack.push_back(BorrowEntry{root_tag, Perm::Unique});
    allocs_.emplace(id, std::move(info));
    return id;
}

void PrecisionState::kill_alloc(std::uint64_t alloc_id, std::string_view reason) {
    if (alloc_id == 0) return;
    auto it = allocs_.find(alloc_id);
    if (it != allocs_.end()) {
        it->second.alive = false;
        it->second.dead_reason = std::string(reason);
        it->second.stack.clear();
    }
    alloc_taint_.erase(alloc_id);
}

void PrecisionState::on_push_frame(Frame& frame) {
    frame.precise_frame_id = next_frame_id_++;
    frame.slot_alloc_ids.clear();
    frame.slot_alloc_ids.reserve(frame.function->slots.size());
    for (const Type& slot_type : frame.function->slots) {
        frame.slot_alloc_ids.push_back(create_alloc(slot_type, 1));
    }
}

void PrecisionState::on_pop_frame(const Frame& frame) {
    for (Index i = 0; i < frame.slot_alloc_ids.size(); ++i) {
        slot_taint_.erase(slot_key(frame.precise_frame_id, i));
        kill_alloc(frame.slot_alloc_ids[i], "scope exited");
    }
}

void PrecisionState::ensure_object_allocs(Object& obj) {
    if (obj.alloc_id == 0) {
        obj.alloc_id = create_alloc(obj.type, 1);
    }
    if (obj.field_alloc_ids.size() >= obj.children.size()) {
        return;
    }
    const std::size_t old_size = obj.field_alloc_ids.size();
    obj.field_alloc_ids.reserve(obj.children.size());
    const Module* mod = obj.origin;
    const StructShape* shape =
        (mod && obj.type.kind == Type::Struct && obj.type.shape < mod->structures.size())
            ? &mod->structures[obj.type.shape]
            : nullptr;
    for (std::size_t i = old_size; i < obj.children.size(); ++i) {
        Type ft = Type::Unit;
        if (shape) {
            if (shape->vector_element.has_value()) {
                ft = *shape->vector_element;
            } else if (i < shape->fields.size()) {
                ft = shape->fields[i];
            }
        }
        obj.field_alloc_ids.push_back(create_alloc(ft, 1));
    }
}

void PrecisionState::on_release_object(Object& obj) {
    kill_alloc(obj.alloc_id, "released allocation");
    obj.alloc_id = 0;
    for (std::uint64_t fid : obj.field_alloc_ids) {
        kill_alloc(fid, "released allocation");
    }
    obj.field_alloc_ids.clear();
}

void PrecisionState::on_vec_push(Object& vec_obj, Type elem_type, bool reallocated) {
    if (reallocated) {
        for (std::uint64_t fid : vec_obj.field_alloc_ids) {
            kill_alloc(fid, "vector reallocated");
        }
        vec_obj.field_alloc_ids.clear();
        vec_obj.field_alloc_ids.reserve(vec_obj.children.size());
        for (std::size_t i = 0; i < vec_obj.children.size(); ++i) {
            vec_obj.field_alloc_ids.push_back(create_alloc(elem_type, 1));
        }
        return;
    }
    ensure_object_allocs(vec_obj);
}

void PrecisionState::on_vec_invalidate_from(Object& vec_obj, std::size_t start_idx, Type elem_type) {
    if (start_idx < vec_obj.field_alloc_ids.size()) {
        for (std::size_t i = start_idx; i < vec_obj.field_alloc_ids.size(); ++i) {
            kill_alloc(vec_obj.field_alloc_ids[i], "vector element invalidated");
        }
        vec_obj.field_alloc_ids.resize(start_idx);
    }
    while (vec_obj.field_alloc_ids.size() < vec_obj.children.size()) {
        vec_obj.field_alloc_ids.push_back(create_alloc(elem_type, 1));
    }
}

void PrecisionState::ensure_array_alloc(ArrayValue& arr, Type elem_type, std::size_t len) {
    if (arr.alloc_id == 0) {
        arr.alloc_id = create_alloc(elem_type, len);
    }
}

std::uint64_t PrecisionState::borrow_from_owner(std::uint64_t alloc_id, bool is_mut) {
    if (alloc_id == 0) return 0;
    auto it = allocs_.find(alloc_id);
    if (it == allocs_.end() || !it->second.alive) return 0;
    auto& stack = it->second.stack;
    if (stack.empty()) {
        stack.push_back(BorrowEntry{next_tag_++, Perm::Unique});
    }
    const std::uint64_t tag = next_tag_++;
    if (is_mut) {
        // Creating an exclusive &mut from the owner invalidates prior derived tags above Root.
        stack.resize(1);
        stack.push_back(BorrowEntry{tag, Perm::Unique});
    } else {
        // Creating a shared &T from the owner pops active non-root Unique borrows while
        // preserving SharedRW raw tags underneath so subsequent raw writes invalidate &T.
        while (stack.size() > 1 && stack.back().perm == Perm::Unique) {
            stack.pop_back();
        }
        stack.push_back(BorrowEntry{tag, Perm::SharedRO});
    }
    return tag;
}

void PrecisionState::convert_ref_to_raw(RawPtrValue& rp, bool is_mut) {
    rp.from_raw_ptr = true;
    if (rp.alloc_id == 0 || rp.borrow_tag == 0) return;
    auto it = allocs_.find(rp.alloc_id);
    if (it == allocs_.end() || !it->second.alive) return;
    auto& stack = it->second.stack;
    auto found = std::find_if(stack.begin(), stack.end(),
                              [&](const BorrowEntry& e) { return e.tag == rp.borrow_tag; });
    if (found != stack.end()) {
        found->perm = is_mut ? Perm::SharedRW : Perm::SharedRO;
    }
}

void PrecisionState::on_owner_write(std::uint64_t alloc_id) {
    if (alloc_id == 0) return;
    auto it = allocs_.find(alloc_id);
    if (it != allocs_.end() && it->second.alive && it->second.stack.size() > 1) {
        it->second.stack.resize(1);
    }
}

bool PrecisionState::types_compatible(Type access_type, Type alloc_type) noexcept {
    if (alloc_type.kind == Type::Unit || access_type.kind == Type::Unit) return true;
    if (access_type.kind != alloc_type.kind) return false;
    if (access_type.kind == Type::Struct || access_type.kind == Type::Array) {
        return access_type.shape == alloc_type.shape;
    }
    return true;
}

bool PrecisionState::check_access(const RawPtrValue& rp, bool is_write, std::optional<Type> access_type,
                                  std::size_t needed_count, std::string& err_out) {
    if (rp.alloc_id == 0) return true;
    auto it = allocs_.find(rp.alloc_id);
    if (it == allocs_.end()) return true;
    auto& info = it->second;
    if (!info.alive) {
        err_out = "[precision-ub] dangling pointer dereference (" + info.dead_reason + ")";
        return false;
    }
    if (rp.offset < 0 || needed_count > rp.extent) {
        err_out = "[precision-ub] out-of-bounds pointer access";
        return false;
    }
    if (rp.from_raw_ptr && access_type.has_value() && !types_compatible(*access_type, info.elem_type)) {
        err_out = "[precision-ub] strict-aliasing type mismatch on raw pointer dereference";
        return false;
    }
    if (rp.borrow_tag != 0) {
        auto found = std::find_if(info.stack.begin(), info.stack.end(),
                                  [&](const BorrowEntry& e) { return e.tag == rp.borrow_tag; });
        if (found == info.stack.end()) {
            err_out = is_write
                ? "[precision-ub] aliasing violation: pointer tag invalidated before write"
                : "[precision-ub] aliasing violation: pointer tag invalidated before read";
            return false;
        }
        const std::size_t idx = static_cast<std::size_t>(found - info.stack.begin());
        if (is_write) {
            if (found->perm == Perm::SharedRO) {
                err_out = "[precision-ub] aliasing violation: write through read-only provenance";
                return false;
            }
            // Stacked Borrows write pops every tag strictly above the writer's tag.
            info.stack.resize(idx + 1);
        } else {
            // Stacked Borrows read pops Unique tags strictly above the reader's tag.
            while (info.stack.size() > idx + 1 && info.stack.back().perm == Perm::Unique) {
                info.stack.pop_back();
            }
        }
    }
    return true;
}

// --- Dynamic post-reveal PHI taint tracking (CL-16) --------------------------

void PrecisionState::set_slot_taint(std::uint64_t frame_id, Index slot, std::uint64_t slot_alloc_id, Position origin) {
    slot_taint_[slot_key(frame_id, slot)] = origin;
    if (slot_alloc_id != 0) alloc_taint_[slot_alloc_id] = origin;
}

void PrecisionState::clear_slot_taint(std::uint64_t frame_id, Index slot, std::uint64_t slot_alloc_id) {
    slot_taint_.erase(slot_key(frame_id, slot));
    if (slot_alloc_id != 0) alloc_taint_.erase(slot_alloc_id);
}

std::optional<Position> PrecisionState::get_slot_taint(std::uint64_t frame_id, Index slot) const {
    auto it = slot_taint_.find(slot_key(frame_id, slot));
    if (it != slot_taint_.end()) return it->second;
    return std::nullopt;
}

void PrecisionState::set_alloc_taint(std::uint64_t alloc_id, Position origin) {
    if (alloc_id != 0) alloc_taint_[alloc_id] = origin;
}

void PrecisionState::clear_alloc_taint(std::uint64_t alloc_id) {
    if (alloc_id != 0) alloc_taint_.erase(alloc_id);
}

std::optional<Position> PrecisionState::get_alloc_taint(std::uint64_t alloc_id) const {
    if (alloc_id == 0) return std::nullopt;
    auto it = alloc_taint_.find(alloc_id);
    if (it != alloc_taint_.end()) return it->second;
    return std::nullopt;
}

std::optional<Position> PrecisionState::any_arg_taint(const Frame& frame, const Instruction& inst) const {
    for (Index arg_slot : inst.args) {
        if (auto orig = get_slot_taint(frame.precise_frame_id, arg_slot)) {
            return orig;
        }
        if (arg_slot < frame.slots.size()) {
            if (const auto* obj = std::get_if<ObjectHandle>(&frame.slots[arg_slot]);
                obj != nullptr && *obj != nullptr && (*obj)->alloc_id != 0) {
                if (auto orig = get_alloc_taint((*obj)->alloc_id)) {
                    return orig;
                }
            }
        }
    }
    return std::nullopt;
}

std::string PrecisionState::source_path_of(std::uint32_t file_id) const {
    if (file_id < module_.sources.size() && !module_.sources[file_id].empty()) {
        return module_.sources[file_id];
    }
    return "<source>";
}

void PrecisionState::warn_if_tainted_sink(std::optional<Position> origin, std::string_view sink_name,
                                          Position sink_pos, std::ostream& audit) const {
    if (!origin.has_value() || suppress_output()) return;
    audit << source_path_of(sink_pos.file) << ':' << sink_pos.line << ':' << sink_pos.column
          << ": [W_PHI_PRECISE] dynamic PHI value (revealed at "
          << source_path_of(origin->file) << ':' << origin->line << ':' << origin->column
          << ") reached plaintext sink '" << sink_name << "'\n";
    audit.flush();
}

} // namespace salus::mir::vm_detail
