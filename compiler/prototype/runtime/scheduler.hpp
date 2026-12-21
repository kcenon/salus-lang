#pragma once

#include <atomic>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <string>

#include "io_reactor.hpp"
#include "live_io.hpp"
#include "routine.hpp"
#include "syntax.hpp"

namespace salus::coop {

// 언어 정리 중 두 번째 패닉이 나면 모든 태스크를 즉시 정지한다.
struct Halt {
    Diagnostic diagnostic;
};

struct Waiter;       // 대기 중인 말단 연산(scheduler.cpp에 정의됨)
struct IoWaiter;     // 비동기 소켓 I/O 대기자(scheduler.cpp에 정의됨)
struct YieldAwaiter; // 자식 우선 spawn 양보
class CpuJobPool;
void poll_pool_job(); // 논리적 차례에 결코 도달하지 못할 수도 있는 커널의 네이티브 루프 백엣지다.
void finish_pool_schedule(); // 순서가 있는 콜백이 이중 패닉으로 종료되기 전에 재실행을 검증한다.

class AtomicI32 {
public:
    explicit AtomicI32(std::int32_t initial) : value_(initial) {}
private:
    friend struct Scheduler;
    std::atomic<std::int32_t> value_;
};

struct ChannelPayload {
    std::int32_t scalar = 0;
    std::shared_ptr<void> boxed{};
};

// 유한 FIFO 채널이다. 불변식: 수신자 대기 => 버퍼 비어 있음; 송신자 대기 => 버퍼 가득 참.
struct Channel {
    explicit Channel(std::int32_t positive_capacity);
    std::int32_t capacity;
    std::deque<ChannelPayload> buffer;
    std::deque<Waiter*> senders;   // 소유하지 않는다. 각 Waiter는 파괴될 때 스스로 연결을 끊는다
    std::deque<Waiter*> receivers;
};

inline constexpr std::size_t kPoolCaptureLimit = 64 * 1024 * 1024;

// 승인된 CPU 작업 하나의 결과 슬롯이며, 작업의 태스크와 해당 스코프의 큐가 공유한다.
struct JobResult {
    std::uint64_t task = 0;            // 작업 태스크 id이며, 트레이스에 표시된다
    std::optional<std::int32_t> value; // 작업이 정상 반환하면 한 번 설정된다
    JobPriority priority = JobPriority::Normal;
    std::uint64_t submitted_at = 0;    // 제출 시 디스패치된 CPU 작업 수
    std::size_t capture_bytes = 0;     // 콜백과 그 캡처가 은퇴할 때까지 차감된다
    std::chrono::steady_clock::time_point submitted_time{}, started_time{}; // 작업 통계에서만 사용한다.
    Position pos;
};

// 스코프에 속한 자식과 제출한 잡의 결과를 묶는다. 부모가 합류하거나 취소할 때는 해당 스코프의 수명 경계를 따른다.
struct Group {
    std::size_t live = 0;          // 이 그룹이나 중첩된 스코프에 생성된 미완료 태스크
    std::deque<Waiter*> joiners;  // 소유하지 않는다
    bool expired = false;          // 스코프의 deadline이 발화했다(또는 열 때 이미 기한이 지났다)
    std::shared_ptr<Group> parent; // 둘러싼 스코프다. 자식이 부모를 소유하며 그 반대는 없다
    std::uint64_t owner = 0;       // 인라인 스코프 본문을 실행하는 태스크(live에 세지 않는다)
    Position deadline_pos{};
    std::int32_t deadline = 0;     // timer != 0일 때 유효하다
    std::uint64_t timer = 0;       // 보류 중인 deadline의 레지스트리 순번, 0 = 없음
    // 이 스코프만의 CPU 작업(일반 spawn이나 중첩 스코프는 제외)이며, 제출 순서를 따른다.
    std::deque<std::shared_ptr<JobResult>> jobs; // 승인되었지만 아직 수집되지 않음
    std::deque<Waiter*> collectors;              // 소유하지 않는다. 가장 오래된 작업이 실행되는 동안 대기한다
};

// 스코프의 지역 취소다. Diagnostic이 아니며 결코 전역 실패가 아니다.
struct Cancelled {
    std::shared_ptr<Group> group;
};

using TaskHit = std::function<void(const char*, Position)>;
using TaskPanic = std::function<void(const char* kind, Position)>;

struct Scheduler {
    explicit Scheduler(const RunOptions& options, TaskHit hit = {});
    ~Scheduler();
    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    int run(Routine<int> main, Position main_pos, std::int32_t initial_tick = 0);
    void set_trace(std::ostream* sink) { trace_ = sink; }
    Routine<int> spawn(std::shared_ptr<Group> group, Routine<int> child, Position pos);
    // 스코프 CPU 작업이다. 작업은 `group`의 일반 자식이다(join은 여전히 이를 기다린다). 그 i32
    // 결과는 next_job이 수집하거나 스코프가 닫힐 때까지 제출 순서대로 큐에 남는다.
    Routine<int> spawn_job(std::shared_ptr<Group> group, Routine<int> child, Position pos, JobPriority priority,
                           std::size_t capture_bytes = 0, std::function<int()> kernel = {}, bool allow_ahead = false);
    Routine<int> next_job(std::shared_ptr<Group> group, Position pos);
    Routine<int> join(std::shared_ptr<Group> group, Position pos);
    Routine<int> send(std::shared_ptr<Channel> channel, std::int32_t value, Position pos);
    Routine<int> receive(std::shared_ptr<Channel> channel, Position pos);
    Routine<int> send_payload(std::shared_ptr<Channel> channel, ChannelPayload value, Position pos);
    Routine<ChannelPayload> receive_payload(std::shared_ptr<Channel> channel, Position pos);
    Routine<int> load(AtomicI32& cell, Position pos, bool synchronous = false);
    Routine<int> store(AtomicI32& cell, std::int32_t value, Position pos, bool synchronous = false,
                       std::optional<std::int32_t>* previous = nullptr);

    // 가상 시간과 구조화된 타임아웃.
    std::shared_ptr<Group> open_scope(std::optional<std::int32_t> deadline, Position pos);
    void leave_scope(const std::shared_ptr<Group>& group) noexcept;
    std::int32_t now() const;
    Routine<int> sleep_until(std::int32_t tick, Position pos);
    // 현재 태스크의 디버거 훅이다. 교착 상태는 스케줄러가 태스크를 깨우기 시작하기 전에
    // 선택된 대기 연산에서 보고된다.
    void observe_panics(TaskPanic observer);
    bool in_task() const noexcept { return current_ != nullptr; }
    bool is_aborting() const noexcept { return aborting_; }
    Routine<live_io::Result> live_io_call(live_io::Op op, live_io::Scalars scalars,
                                          live_io::Resources resources,
                                          std::string text, std::string extra);
    [[noreturn]] void fail(const char* kind, Position pos, const char* message);
    [[noreturn]] void fail_host(const char* kind, Position pos, const char* message); // 워커 풀의 한계다(note_host_limit 뒤의 fail).

private:
    friend struct Waiter;
    friend struct IoWaiter;
    friend struct YieldAwaiter;
    struct Task;
    using TaskId = std::uint64_t;

    // 같은 틱에서는 sleep 중인 태스크를 깨우기 전에 deadline을 먼저 만료시키고, 그다음 등록 순서를 따른다.
    enum class TimerKind { Deadline, Sleep };
    struct TimerKey {
        std::int32_t tick = 0;
        TimerKind kind = TimerKind::Deadline;
        std::uint64_t seq = 0;
        auto operator<=>(const TimerKey&) const = default;
    };
    struct Timer {
        std::weak_ptr<Group> group; // deadline 항목
        Waiter* waiter = nullptr;   // sleep 항목(Waiter가 스스로 연결을 끊는다)
    };

    Task* enter();
    [[noreturn]] void throw_abort() const;
    void emit(TaskId id, const std::string& event, const char* point = nullptr, Position pos = {});
    void wake(Waiter* waiter);
    Task* add_task(Routine<int> root, std::shared_ptr<Group> group);
    void queue_child(TaskId id);
    void refresh_ready_job();
    Routine<int> pooled_result();
    Task* next_pool_job();
    void dispatch_pool_job(Task& task);
    void dispatch_by_worker_order(Task& selected);
    void stop_pool_jobs();
    void finish(Task* t, int& main_result);
    void complete_job(Task& t, std::int32_t value);
    void retire(TaskId id);
    void begin_abort(std::exception_ptr error);
    void deadlock();
    bool can_switch() const;
    TaskId take_ready();
    void clear_tasks();
    bool timer_live(const Timer& timer) const;
    bool advance_clock();
    void expire(const std::shared_ptr<Group>& group);

    bool child_first_;
    bool newest_first_;
    ScheduleRun* choices_;
    ScheduleTape* tape_;
    std::ostream* trace_;
    TaskHit hit_;
    bool running_ = false;
    bool aborting_ = false;
    TaskId next_id_ = 0;
    std::uint64_t seq_ = 0;
    Task* current_ = nullptr;
    Position main_pos_{};
    std::deque<TaskId> ready_;
    // 선택된 작업만 일반 준비 태스크와 경쟁한다. 각 우선순위 레인은 FIFO다.
    std::array<std::deque<TaskId>, job_priority_names.size()> pending_jobs_;
    std::optional<TaskId> ready_job_;
    std::uint64_t jobs_dispatched_ = 0;
    unsigned job_workers_;
    std::ostream* job_stats_;
    WorkerPriorities worker_priorities_;
    std::unique_ptr<CpuJobPool> pool_;
    unsigned reserved_workers_ = 0; // 승인된 콜백은 논리적 차례가 올 때까지 슬롯을 유지한다.
    std::uint64_t pool_dispatched_ = 0;
    std::size_t pool_jobs_ = 0, capture_bytes_ = 0;
    std::atomic<std::size_t> waiting_jobs_{0};
    std::size_t peak_pending_ = 0, peak_bytes_ = 0;
    std::map<TaskId, std::unique_ptr<Task>> tasks_;
    std::exception_ptr first_error_;
    std::int32_t now_ = 0;
    std::uint64_t timer_seq_ = 0;
    std::map<TimerKey, Timer> timers_;
    std::unique_ptr<IoReactor> io_reactor_;
};

} // namespace salus::coop
