#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace salus::coop {

struct TapeEvent {
    enum class Kind { Dispatch, Clock };
    Kind kind;
    std::uint64_t value, width;
    bool operator==(const TapeEvent&) const = default;
};

class ScheduleTape {
public:
    static constexpr std::size_t kMaxEvents = 1'000'000;

    ScheduleTape();
    explicit ScheduleTape(std::vector<TapeEvent> expected);

    std::uint64_t dispatch(const std::deque<std::uint64_t>& ready, std::uint64_t actual);
    void clock(std::int32_t tick);
    void finish() const;
    std::vector<TapeEvent> take_events() &&;

private:
    void append(const TapeEvent& event);
    const TapeEvent& expect(TapeEvent::Kind kind) const;

    bool replaying_ = false;
    std::vector<TapeEvent> events_;
    std::size_t cursor_ = 0;
};

}  // namespace salus::coop
