#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace salus::coop {

// 경합 결정 하나: 고른 태스크 id와 그 시점 ready 집합의 크기.
struct ScheduleChoice {
    std::uint64_t task, width;
    bool operator==(const ScheduleChoice&) const = default;
};

using SchedulePath = std::vector<ScheduleChoice>;

// 정규형 토큰 "v1" 또는 "v1.TASK/WIDTH.TASK/WIDTH..."만 받아들이고, 그 밖에는 nullopt를 돌려준다.
std::optional<SchedulePath> parse_schedule_path(std::string_view text);
std::string format_schedule_path(const SchedulePath& path);

// 재생하는 경로가 실제 스케줄과 어긋날 때 던진다.
class ScheduleMismatch : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// prefix를 엄격하게 재생하고, 그 뒤로는 가장 작은 ready id를 고른다.
// 처음 depth개의 경합 결정만 추적해 사전순 깊이 우선 탐색의 다음 경로를 만든다.
class ScheduleRun {
public:
    explicit ScheduleRun(SchedulePath prefix, std::size_t depth = 0);
    const SchedulePath& prefix() const { return prefix_; }

    // ready는 오름차순, 중복 없음, 크기 2 이상이어야 한다.
    // 태스크 ID뿐 아니라 선택 당시의 후보 수도 대조한다. 이전 실행과 준비 집합의 크기가 달라지면 같은 경로로 해석할 수 없다.
    std::uint64_t choose(const std::vector<std::uint64_t>& ready);
    // prefix를 다 소비하지 못했다면 ScheduleMismatch를 던진다.
    void finish() const;
    // 다음에 탐색할 경로. 탐색이 끝났다면 nullopt.
    std::optional<SchedulePath> next_path() const;
    // depth를 넘어선 결정이 한 번이라도 있었는지.
    bool depth_limited() const;

private:
    // 추적한 결정: 실제 선택과 바로 다음으로 큰 대안(있을 때만).
    struct Branch {
        ScheduleChoice taken;
        std::optional<std::uint64_t> sibling;
    };

    SchedulePath prefix_;
    std::size_t depth_;
    std::size_t decisions_ = 0;
    std::vector<Branch> branches_;  // 최대 depth개
};

}  // namespace salus::coop
