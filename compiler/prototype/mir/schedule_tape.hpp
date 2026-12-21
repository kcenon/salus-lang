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

// 재생이 같은 결과를 약속할 수 없는 실행 파일의 한계(기준 실행기 AST·MIR·--job-workers 0에 없는 워커 풀의 등급·대기
// 잡·캡처 한도와 풀 시작 실패, 그때의 자원에 달린 호스트 스레드 시작 실패)로 실행을 멈췄는지다. 진단은 그대로
// E_RUNTIME이며, 네이티브 기록은 이 표지가 선 실패를 재생할 수 있는 결과로 게시하지 않는다. 스케줄러가 한계에서
// 세우고 기록 세션을 시작할 때 지운다. 진단 문구는 비교하지 않는다.
// CpuPool은 워커 풀(--job-workers 0이면 쓰지 않는다)의 한계이고, Host는 협력 태스크의 호스트 스레드처럼 워커 수와
// 상관없는 한계다. 한 실행에서 처음 세운 종류를 유지한다.
enum class HostLimit { None, CpuPool, Host };
void note_host_limit(HostLimit kind);
HostLimit host_limit_reached();
void reset_host_limit();

// 태스크 배정과 가상 시각 변경을 순서대로 기록한다. 재생 시 서로 다른 종류의 사건이 끼어도 일치 여부를 확인할 수 있다.
class ScheduleTape {
public:
    static constexpr std::size_t kMaxEvents = 1'000'000;

    ScheduleTape();
    explicit ScheduleTape(std::vector<TapeEvent> expected);

    std::uint64_t dispatch(const std::deque<std::uint64_t>& ready, std::uint64_t actual);
    void clock(std::int32_t tick);
    void finish() const;
    // 기록하면 지금까지 남긴 사건 수, 재생하면 지금까지 소비한 사건 수다(중단 기록의 끝난 자리에서 대조한다).
    std::size_t position() const { return replaying_ ? cursor_ : events_.size(); }
    // 중단 기록의 끝난 자리에서 실제 실행으로 이어 갔다(mir.hpp의 Ending::resume). 그 뒤로는 기록한 사건과 대조하지도 새 사건을
    // 남기지도 않고 스케줄러의 선택을 그대로 돌려준다(기록하지 않는 debug와 같은 스케줄). 남은 사건도 검사하지 않는다.
    void detach() { detached_ = true; }
    // 끝난 자리에서 이어 간 세션을 새 기록으로 남긴다(replay --debug --record, cli_recording.cpp). 그 자리까지 소비한 사건만
    // 남기고(기록 세션이 끝난 뒤의 되감기가 남긴 나머지는 이 실행에 일어나지 않는다) 기록 모드로 바뀐다. 그 뒤로는 기록하는
    // 세션과 같이 실제 선택을 남기므로, 앞부분과 이어 간 실행의 사건이 빠지거나 겹치지 않고 하나의 테이프가 된다.
    void record_from_here();
    std::vector<TapeEvent> take_events() &&;

private:
    void append(const TapeEvent& event);
    const TapeEvent& expect(TapeEvent::Kind kind) const;

    bool replaying_ = false;
    bool detached_ = false;
    std::vector<TapeEvent> events_;
    std::size_t cursor_ = 0;
};

}  // namespace salus::coop
