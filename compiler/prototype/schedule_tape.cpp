#include "schedule_tape.hpp"

#include <algorithm>
#include <atomic>
#include <utility>

#include "schedule_path.hpp"

namespace salus::coop {

namespace {
std::atomic<HostLimit> host_limited{HostLimit::None};
} // namespace

void note_host_limit(HostLimit kind) {
    auto none = HostLimit::None;
    host_limited.compare_exchange_strong(none, kind, std::memory_order_relaxed);
}
HostLimit host_limit_reached() { return host_limited.load(std::memory_order_relaxed); }
void reset_host_limit() { host_limited.store(HostLimit::None, std::memory_order_relaxed); }

ScheduleTape::ScheduleTape() = default;

ScheduleTape::ScheduleTape(std::vector<TapeEvent> expected)
    : replaying_(true), events_(std::move(expected)) {
    if (events_.size() > kMaxEvents) {
        throw ScheduleMismatch("Schedule replay rejected: the recording exceeds the event limit.");
    }
}

// 기록 모드는 실제로 고른 태스크를 남기고 재생 모드는 기록된 선택이 지금도 가능한지 확인한다.
std::uint64_t ScheduleTape::dispatch(const std::deque<std::uint64_t>& ready, std::uint64_t actual) {
    if (ready.size() <= 1 || detached_) {
        return actual;
    }
    const auto width = static_cast<std::uint64_t>(ready.size());
    if (!replaying_) {
        append({TapeEvent::Kind::Dispatch, actual, width});
        return actual;
    }
    const TapeEvent& event = expect(TapeEvent::Kind::Dispatch);
    if (event.width != width) {
        throw ScheduleMismatch("Schedule replay mismatch: the ready-queue width differs from the recording.");
    }
    if (std::find(ready.begin(), ready.end(), event.value) == ready.end()) {
        throw ScheduleMismatch("Schedule replay mismatch: the recorded task is not in the ready queue.");
    }
    ++cursor_;
    return event.value;
}

void ScheduleTape::clock(std::int32_t tick) {
    if (detached_) return;
    const TapeEvent event{TapeEvent::Kind::Clock, static_cast<std::uint64_t>(tick), 0};
    if (!replaying_) {
        append(event);
        return;
    }
    if (expect(TapeEvent::Kind::Clock) != event) {
        throw ScheduleMismatch("Schedule replay mismatch: the virtual clock jump differs from the recording.");
    }
    ++cursor_;
}

// 실행이 끝났을 때 소비하지 않은 사건이 남았는지도 검사해 일부만 일치하는 재생을 감지한다.
void ScheduleTape::finish() const {
    if (replaying_ && !detached_ && cursor_ != events_.size()) {
        throw ScheduleMismatch("Schedule replay unfinished: recorded events remain unconsumed.");
    }
}

void ScheduleTape::record_from_here() {
    events_.resize(cursor_);
    replaying_ = false;
}

std::vector<TapeEvent> ScheduleTape::take_events() && {
    return std::move(events_);
}

void ScheduleTape::append(const TapeEvent& event) {
    if (events_.size() >= kMaxEvents) {
        throw ScheduleMismatch("Schedule recording overflow: the event limit was exceeded.");
    }
    events_.push_back(event);
}

const TapeEvent& ScheduleTape::expect(TapeEvent::Kind kind) const {
    if (cursor_ == events_.size()) {
        throw ScheduleMismatch("Schedule replay exhausted: the program performed more scheduling events than were recorded.");
    }
    const TapeEvent& event = events_[cursor_];
    if (event.kind != kind) {
        throw ScheduleMismatch("Schedule replay mismatch: the event kind differs from the recording.");
    }
    return event;
}

}  // namespace salus::coop
