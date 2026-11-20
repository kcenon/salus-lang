#include "schedule_path.hpp"

#include <algorithm>
#include <charconv>
#include <functional>
#include <system_error>
#include <utility>

namespace salus::coop {
namespace {

// text 앞의 정규형 부호 없는 십진수 하나를 읽고 소비한다.
// 부호, 공백, 선행 0("0" 자체는 허용), uint64 오버플로는 거부한다.
bool read_number(std::string_view& text, std::uint64_t& value) {
    if (text.empty()) return false;
    const char* first = text.data();
    const auto [last, error] = std::from_chars(first, first + text.size(), value);
    const auto length = static_cast<std::size_t>(last - first);
    if (error != std::errc{} || (text.front() == '0' && length > 1)) {
        return false;
    }
    text.remove_prefix(length);
    return true;
}

}  // namespace

std::optional<SchedulePath> parse_schedule_path(std::string_view text) {
    if (!text.starts_with("v1")) {
        return std::nullopt;
    }
    text.remove_prefix(2);
    SchedulePath path;
    while (!text.empty()) {
        ScheduleChoice choice{};
        if (!text.starts_with('.')) {
            return std::nullopt;
        }
        text.remove_prefix(1);
        if (!read_number(text, choice.task) || !text.starts_with('/')) {
            return std::nullopt;
        }
        text.remove_prefix(1);
        if (!read_number(text, choice.width) || choice.width < 2) {
            return std::nullopt;
        }
        path.push_back(choice);
    }
    return path;
}

std::string format_schedule_path(const SchedulePath& path) {
    std::string text = "v1";
    for (const ScheduleChoice& choice : path) {
        text += '.';
        text += std::to_string(choice.task);
        text += '/';
        text += std::to_string(choice.width);
    }
    return text;
}

ScheduleRun::ScheduleRun(SchedulePath prefix, std::size_t depth)
    : prefix_(std::move(prefix)), depth_(depth) {}

// 기록한 접두사 안에서는 준비된 태스크 중 지정된 ID가 있는지 확인한다. 그 이후의 선택은 다음 탐색 경로를 구성하는 데 쓰인다.
std::uint64_t ScheduleRun::choose(const std::vector<std::uint64_t>& ready) {
    if (ready.size() < 2 ||
        std::adjacent_find(ready.begin(), ready.end(), std::greater_equal<>{}) != ready.end()) {
        throw std::invalid_argument("ready tasks must be at least two unique ids in ascending order");
    }
    // prefix가 남아 있으면 그대로 따르고, 아니면 가장 작은 id를 고른다.
    ScheduleChoice taken{ready.front(), ready.size()};
    if (decisions_ < prefix_.size()) {
        taken = prefix_[decisions_];
        if (taken.width != ready.size()) {
            throw ScheduleMismatch("schedule prefix width does not match the number of ready tasks");
        }
        if (!std::binary_search(ready.begin(), ready.end(), taken.task)) {
            throw ScheduleMismatch("schedule prefix task is not among the ready tasks");
        }
    }
    // 처음 depth개의 결정만 실제 선택과 바로 다음으로 큰 대안을 기록한다.
    if (decisions_ < depth_) {
        std::optional<std::uint64_t> sibling;
        const auto next = std::upper_bound(ready.begin(), ready.end(), taken.task);
        if (next != ready.end()) {
            sibling = *next;
        }
        branches_.push_back({taken, sibling});
    }
    ++decisions_;
    return taken.task;
}

void ScheduleRun::finish() const {
    if (decisions_ < prefix_.size()) {
        throw ScheduleMismatch("schedule run finished before consuming the whole prefix");
    }
}

// 저장한 경합 선택을 뒤에서부터 살펴 아직 시도하지 않은 분기를 고른다. 이미 실행한 전체 경로들을 메모리에 보관할 필요가 없다.
std::optional<SchedulePath> ScheduleRun::next_path() const {
    // 다음 대안이 있는 가장 깊은 추적 결정을 찾는다.
    std::size_t level = branches_.size();
    while (level > 0 && !branches_[level - 1].sibling) {
        --level;
    }
    if (level == 0) {
        return std::nullopt;
    }
    // 그 앞까지의 실제 선택 + 대안 하나. 더 깊은 결정은 버린다.
    SchedulePath path;
    path.reserve(level);
    for (std::size_t i = 0; i + 1 < level; ++i) {
        path.push_back(branches_[i].taken);
    }
    const Branch& branch = branches_[level - 1];
    path.push_back({*branch.sibling, branch.taken.width});
    return path;
}

bool ScheduleRun::depth_limited() const {
    return decisions_ > depth_;
}

}  // namespace salus::coop
