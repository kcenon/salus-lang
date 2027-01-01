#pragma once

#include "live_io.hpp"
#include "mir.hpp"
#include "schedule_tape.hpp"

#include <cstdint>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace salus::mir::vm_detail {

struct Frame;
struct Object;
struct ArrayValue;
struct RawPtrValue;

// Exception used by the terminal precision debugger to unwind mir::run cleanly
// and deterministically fast-forward to an earlier recorded statement step.
struct RewindRequested {
    std::uint64_t target_step = 1;
};

struct RecordedLiveIoEffect {
    live_io::Op op = live_io::Op::FileRead;
    bool ok = true;
    std::string error_msg;
    std::int32_t integer = 0;
    std::int64_t integer64 = 0;
    bool has_i64 = false;
    std::optional<std::string> text;
};

struct RecordedAuditEffect {
    bool ok = true;
    std::string error_msg;
};

struct RecordedStdinEffect {
    bool ok = true;
    std::string line;
};

// Shared across rewind restarts within a single `salus debug --precise` session.
// Records non-deterministic external effects and cooperative scheduling events
// during live execution, then replays them without emitting live external effects
// after a rewind and enforces the CL-48 recorded-range halt boundary.
class PrecisionTimeline {
public:
    bool rewound_mode() const noexcept { return frozen_boundary_step_.has_value(); }
    bool fast_forwarding() const noexcept { return fast_forward_target_.has_value(); }
    bool suppress_output() const noexcept { return rewound_mode() || fast_forwarding(); }

    std::uint64_t current_step() const noexcept { return current_step_; }
    std::uint64_t max_recorded_step() const noexcept { return max_recorded_step_; }
    std::optional<std::uint64_t> frozen_boundary() const noexcept { return frozen_boundary_step_; }
    std::uint64_t irreversible_barrier() const noexcept { return irreversible_barrier_step_; }

    std::uint64_t advance_step() noexcept;
    void finish_fast_forward() noexcept { fast_forward_target_.reset(); }
    bool reached_fast_forward_target() const noexcept {
        return fast_forward_target_.has_value() && current_step_ >= *fast_forward_target_;
    }
    bool at_frozen_boundary() const noexcept {
        return frozen_boundary_step_.has_value() && current_step_ >= *frozen_boundary_step_;
    }

    void begin_rewind(std::uint64_t target_step) noexcept;
    void mark_irreversible_effect() noexcept;

    static bool is_stateful_irreversible_live_io(live_io::Op op) noexcept;
    static bool is_recordable_external_live_io(live_io::Op op) noexcept;

    bool has_recorded_live_io() const noexcept {
        return rewound_mode() && live_io_cursor_ < live_io_log_.size();
    }
    RecordedLiveIoEffect next_recorded_live_io();
    void record_live_io(RecordedLiveIoEffect effect);

    bool has_recorded_audit() const noexcept {
        return rewound_mode() && audit_cursor_ < audit_log_.size();
    }
    RecordedAuditEffect next_recorded_audit();
    void record_audit(RecordedAuditEffect effect);

    bool has_recorded_stdin() const noexcept {
        return rewound_mode() && stdin_cursor_ < stdin_log_.size();
    }
    RecordedStdinEffect next_recorded_stdin();
    void record_stdin(RecordedStdinEffect effect);

    coop::ScheduleTape* active_tape();
    void finalize_forward_tape();

private:
    std::uint64_t current_step_ = 0;
    std::uint64_t max_recorded_step_ = 0;
    std::optional<std::uint64_t> frozen_boundary_step_;
    std::optional<std::uint64_t> fast_forward_target_;
    std::uint64_t irreversible_barrier_step_ = 0;

    std::vector<RecordedLiveIoEffect> live_io_log_;
    std::size_t live_io_cursor_ = 0;
    std::vector<RecordedAuditEffect> audit_log_;
    std::size_t audit_cursor_ = 0;
    std::vector<RecordedStdinEffect> stdin_log_;
    std::size_t stdin_cursor_ = 0;

    std::vector<coop::TapeEvent> recorded_tape_events_;
    std::optional<coop::ScheduleTape> active_tape_;
    bool tape_recorded_ = false;
};

// Per-execution MIR precision engine implementing:
// 1. Provenance & Stacked-Borrows-lite UB detection (CL-16, CL-25)
// 2. Dynamic post-reveal PHI taint propagation & plaintext sink warnings (CL-16)
// 3. Delegation to optional PrecisionTimeline for time-travel debugging (CL-16, CL-48)
class PrecisionState {
public:
    enum class Perm : std::uint8_t { Unique, SharedRO, SharedRW };

    struct BorrowEntry {
        std::uint64_t tag = 0;
        Perm perm = Perm::Unique;
    };

    struct AllocInfo {
        bool alive = true;
        Type elem_type = Type::Unit;
        std::size_t extent = 1;
        std::string dead_reason;
        std::vector<BorrowEntry> stack;
    };

    explicit PrecisionState(const Module& module, PrecisionTimeline* timeline = nullptr)
        : module_(module), timeline_(timeline) {}

    PrecisionTimeline* timeline() const noexcept { return timeline_; }
    bool suppress_output() const noexcept { return timeline_ && timeline_->suppress_output(); }

    // --- Allocation & provenance lifecycle (CL-16, CL-25) ---
    std::uint64_t create_alloc(Type elem_type, std::size_t extent = 1);
    void kill_alloc(std::uint64_t alloc_id, std::string_view reason);

    void on_push_frame(Frame& frame);
    void on_pop_frame(const Frame& frame);
    void ensure_object_allocs(Object& obj);
    void on_release_object(Object& obj);
    void on_vec_push(Object& vec_obj, Type elem_type, bool reallocated);
    void on_vec_invalidate_from(Object& vec_obj, std::size_t start_idx, Type elem_type);
    void ensure_array_alloc(ArrayValue& arr, Type elem_type, std::size_t len);

    // --- Borrow stack transitions ---
    std::uint64_t borrow_from_owner(std::uint64_t alloc_id, bool is_mut);
    void convert_ref_to_raw(RawPtrValue& rp, bool is_mut);
    void on_owner_write(std::uint64_t alloc_id);

    // --- Access checking BEFORE raw/ref dereference ---
    bool check_access(const RawPtrValue& rp, bool is_write, std::optional<Type> access_type,
                      std::size_t needed_count, std::string& err_out);

    // --- Dynamic post-reveal PHI taint tracking (CL-16) ---
    void set_slot_taint(std::uint64_t frame_id, Index slot, std::uint64_t slot_alloc_id, Position origin);
    void clear_slot_taint(std::uint64_t frame_id, Index slot, std::uint64_t slot_alloc_id);
    std::optional<Position> get_slot_taint(std::uint64_t frame_id, Index slot) const;
    void set_alloc_taint(std::uint64_t alloc_id, Position origin);
    void clear_alloc_taint(std::uint64_t alloc_id);
    std::optional<Position> get_alloc_taint(std::uint64_t alloc_id) const;
    std::optional<Position> any_arg_taint(const Frame& frame, const Instruction& inst) const;

    void warn_if_tainted_sink(std::optional<Position> origin, std::string_view sink_name,
                              Position sink_pos, std::ostream& audit) const;

private:
    static std::uint64_t slot_key(std::uint64_t frame_id, Index slot) noexcept {
        return (frame_id << 24) | static_cast<std::uint64_t>(slot & 0xFFFFFFu);
    }
    static bool types_compatible(Type access_type, Type alloc_type) noexcept;
    std::string source_path_of(std::uint32_t file_id) const;

    const Module& module_;
    PrecisionTimeline* timeline_ = nullptr;
    std::uint64_t next_frame_id_ = 1;
    std::uint64_t next_alloc_id_ = 1;
    std::uint64_t next_tag_ = 1;
    std::unordered_map<std::uint64_t, AllocInfo> allocs_;
    std::unordered_map<std::uint64_t, Position> slot_taint_;
    std::unordered_map<std::uint64_t, Position> alloc_taint_;
};

} // namespace salus::mir::vm_detail
