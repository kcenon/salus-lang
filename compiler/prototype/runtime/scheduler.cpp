#include "scheduler.hpp"
#include "cpu_job_pool.hpp"
#include "schedule_path.hpp"
#include "schedule_tape.hpp"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace salus::coop {

enum class Op { Send, Receive, Join, Sleep, Collect };

static const char* op_name(Op op) {
    switch (op) {
    case Op::Send: return "send";
    case Op::Receive: return "receive";
    case Op::Join: return "join";
    case Op::Sleep: return "sleep";
    case Op::Collect: return "collect";
    }
    return "?";
}

// join과 collect는 다른 태스크가 끝나기만을 기다린다.
static bool waits_on_tasks(Op op) { return op == Op::Join || op == Op::Collect; }

// `outer`가 `inner`이거나 그것을 둘러싼 스코프 중 하나이면 참이다.
static bool contains(const Group* outer, const Group* inner) noexcept {
    if (!outer) return false;
    for (const Group* p = inner; p; p = p->parent.get())
        if (p == outer) return true;
    return false;
}

static bool chain_expired(const Group* g) noexcept {
    for (const Group* p = g; p; p = p->parent.get())
        if (p->expired) return true;
    return false;
}

namespace {
struct PoolTicket {
    std::function<int()> kernel;
    std::future<int> result;
    std::atomic_bool stop{false};
    bool dispatched = false;
    bool allow_ahead = false;
    std::uint64_t submitted_at = 0;
    CpuJobPool::Claim claim{};
};

constexpr unsigned help_interval = 4096;
struct PoolExecution {
    const std::atomic_bool& stop;
    const ScheduleRun* schedule;
    bool yield_ordered;
    unsigned worker;
    unsigned remaining = help_interval;
};
thread_local PoolExecution* active_job = nullptr;
struct DiscardedJob {};

struct JobChoice {
    std::optional<std::uint64_t> id;
    std::uint64_t rank = 0;
    void consider(std::uint64_t candidate, JobPriority priority, std::uint64_t waited) {
        const auto effective = std::min<std::uint64_t>(static_cast<unsigned>(JobPriority::High),
                                                        static_cast<unsigned>(priority) + waited / 8);
        if (!id || effective > rank || (effective == rank && candidate < *id)) {
            id = candidate;
            rank = effective;
        }
    }
};
} // namespace

// 긴 네이티브 잡의 루프도 취소와 양보를 관찰한다. 이미 기다리는 잡을 맡은 워커가 다시 진행할 기회를 준다.
void poll_pool_job() {
    if (!active_job) return;
    auto& job = *active_job;
    if (job.stop.load(std::memory_order_acquire)) throw DiscardedJob{};
    if (job.yield_ordered && --job.remaining == 0) {
        job.remaining = help_interval;
        CpuJobPool::yield_current_worker_for_awaited(job.worker);
        if (job.stop.load(std::memory_order_acquire)) throw DiscardedJob{};
    }
}

void finish_pool_schedule() {
    if (active_job && active_job->schedule) active_job->schedule->finish();
}

struct Scheduler::Task {
    enum class State { Ready, Running, Blocked };
    TaskId id = 0;
    Routine<int> root;               // 태스크의 프레임 체인 전체를 소유한다
    std::shared_ptr<Group> group;    // 스폰 그룹(루트 태스크면 null)이며, 그 체인을 살아 있게 유지한다
    std::shared_ptr<Group> scope;    // 가장 안쪽의 활성 스코프(스폰 그룹에서 시작한다)
    std::shared_ptr<Group> pending;  // 전달되지 않은 로컬 취소 대상
    std::coroutine_handle<> resume;  // 다음에 재개할 지점(루트 시작, 대기 중인 리프 또는 yield)
    State state = State::Ready;
    bool started = false;
    TaskPanic panic;
    Waiter* blocked = nullptr;
    IoWaiter* io_blocked = nullptr;
    std::uint64_t block_seq = 0;
    std::shared_ptr<JobResult> job;  // finish()가 채우는 CPU 작업의 결과 슬롯
    std::shared_ptr<PoolTicket> pooled;
};

// send/receive/join/sleep/collect 루틴의 프레임 안에 사는 리프 awaiter다.
struct Waiter {
    Scheduler* s;
    Op op;
    Position pos;
    Channel* ch;
    Group* group;
    std::int32_t value; // Op::Sleep이면 깨어날 틱
    ChannelPayload payload{};
    ChannelPayload* payload_out = nullptr;
    Scheduler::Task* task = nullptr;
    Scheduler::TimerKey key{};
    bool parked = false;
    bool suspended = false;

    Waiter(Scheduler* s_, Op op_, Position pos_, Channel* ch_, Group* g_, std::int32_t v_,
           ChannelPayload p_ = {}, ChannelPayload* out_ = nullptr)
        : s(s_), op(op_), pos(pos_), ch(ch_), group(g_), value(v_), payload(std::move(p_)), payload_out(out_) {}
    Waiter(const Waiter&) = delete;
    Waiter& operator=(const Waiter&) = delete;
    ~Waiter() {
        if (parked) unlink();
    }

    std::deque<Waiter*>& list() {
        if (op == Op::Send) return ch->senders;
        if (op == Op::Receive) return ch->receivers;
        if (op == Op::Collect) return group->collectors;
        return group->joiners;
    }
    void unlink() {
        if (op == Op::Sleep) {
            s->timers_.erase(key);
        } else {
            auto& l = list();
            l.erase(std::remove(l.begin(), l.end(), this), l.end());
        }
        parked = false;
        if (task && task->blocked == this) task->blocked = nullptr;
    }

    bool await_ready() {
        task = s->enter();
        bool ready;
        if (op == Op::Send) ready = ch->buffer.size() < static_cast<std::size_t>(ch->capacity);
        else if (op == Op::Receive) ready = !ch->buffer.empty();
        else if (op == Op::Sleep) ready = value <= s->now_;
        else if (op == Op::Collect) { // enter() 이후다. 취소된 collect는 절대 패닉하지 않는다
            if (group->jobs.empty()) s->fail("job", pos, "no CPU job to collect in this scope");
            ready = group->jobs.front()->value.has_value();
        } else ready = group->live == 0;
        s->emit(task->id, std::string(ready ? "await-ready op=" : "await-suspend op=") + op_name(op),
                ready ? "task.await-ready" : "task.await-suspend", pos);
        if (!ready) return false;
        if (op == Op::Send) {
            if (!ch->receivers.empty()) { // 가장 오래된 수신자에게 직접 넘긴다
                Waiter* r = ch->receivers.front();
                ch->receivers.pop_front();
                r->payload = std::move(payload);
                s->emit(task->id, "send", "task.send", pos);
                s->wake(r);
            } else {
                ch->buffer.push_back(std::move(payload));
                s->emit(task->id, "send", "task.send", pos);
            }
        } else if (op == Op::Receive) {
            payload = std::move(ch->buffer.front());
            ch->buffer.pop_front();
            s->emit(task->id, "receive", "task.receive", pos);
            if (!ch->senders.empty()) { // 가장 오래 막힌 송신자의 값을 순서대로 받아들인다
                Waiter* w = ch->senders.front();
                ch->senders.pop_front();
                ch->buffer.push_back(std::move(w->payload));
                s->emit(w->task->id, "send", "task.send", w->pos);
                s->wake(w);
            }
        }
        return true;
    }

    void await_suspend(std::coroutine_handle<> h) {
        if (op == Op::Sleep) {
            key = Scheduler::TimerKey{value, Scheduler::TimerKind::Sleep, ++s->timer_seq_};
            s->timers_.emplace(key, Scheduler::Timer{{}, this});
            s->emit(task->id, "timer op=sleep tick=" + std::to_string(value), "task.timer", pos);
        } else {
            list().push_back(this);
        }
        parked = true;
        suspended = true;
        task->resume = h;
        task->state = Scheduler::Task::State::Blocked;
        task->blocked = this;
        task->block_seq = ++s->seq_;
    }

    std::int32_t await_resume() {
        s->enter(); // 다른 연산이 이미 이 태스크를 깨웠더라도 다시 검사한다.
        if (op == Op::Join) s->emit(task->id, "join", "task.scope-join", pos);
        if (op == Op::Receive && suspended) s->emit(task->id, "receive", "task.receive", pos);
        if (op == Op::Receive && payload_out) {
            *payload_out = std::move(payload);
            return payload_out->scalar;
        }
        return value;
    }
};

struct YieldAwaiter {
    Scheduler* s;
    Scheduler::Task* task;
    bool await_ready() noexcept { return false; }
    void await_suspend(std::coroutine_handle<> h) {
        task->resume = h;
        task->state = Scheduler::Task::State::Ready;
        s->ready_.push_back(task->id);
    }
    void await_resume() {
        s->enter();
    }
};

struct IoWaiter {
    Scheduler* s;
    int fd;
    IoInterest interest;
    IoReactor::TimePoint deadline;
    Scheduler::Task* task = nullptr;
    std::uint64_t token = 0;
    std::int32_t status = 0;
    bool parked = false;

    IoWaiter(Scheduler* s_, int fd_, IoInterest interest_, IoReactor::TimePoint deadline_)
        : s(s_), fd(fd_), interest(interest_), deadline(deadline_) {}
    IoWaiter(const IoWaiter&) = delete;
    IoWaiter& operator=(const IoWaiter&) = delete;
    ~IoWaiter() { unlink(); }

    void unlink() {
        if (parked && s && s->io_reactor_) {
            s->io_reactor_->cancel_wait(token);
        }
        parked = false;
        if (task && task->io_blocked == this) task->io_blocked = nullptr;
    }

    bool await_ready() {
        task = s->enter();
        return false;
    }

    void await_suspend(std::coroutine_handle<> h) {
        if (!s->io_reactor_) s->io_reactor_ = std::make_unique<IoReactor>();
        parked = true;
        task->resume = h;
        task->state = Scheduler::Task::State::Blocked;
        task->io_blocked = this;
        task->block_seq = ++s->seq_;
        token = s->io_reactor_->register_wait(fd, interest, deadline, [this](std::int32_t st) {
            this->status = st;
            this->parked = false;
            Scheduler::Task* t = this->task;
            if (!t) return;
            t->io_blocked = nullptr;
            t->state = Scheduler::Task::State::Ready;
            this->s->ready_.push_back(t->id);
        });
    }

    std::int32_t await_resume() {
        s->enter();
        return status;
    }
};

Channel::Channel(std::int32_t positive_capacity) : capacity(positive_capacity) {
    if (positive_capacity <= 0) throw std::invalid_argument("channel capacity must be positive");
}

Scheduler::Scheduler(const RunOptions& options, TaskHit hit)
    : child_first_(options.child_first), newest_first_(options.newest_first), choices_(options.choices), tape_(options.tape),
      trace_(options.task_trace), hit_(std::move(hit)), job_workers_(options.job_workers),
      job_stats_(options.job_stats), worker_priorities_(options.worker_priorities) {
    if (!worker_priorities_.empty() && worker_priorities_.size() != job_workers_)
        throw std::invalid_argument("native worker count and priority lists must match");
}

Scheduler::~Scheduler() {
    clear_tasks();
    timers_.clear();
}

// 모든 중단 지점에서 전역 중단이 대기 중인 로컬 취소보다 우선한다.
Scheduler::Task* Scheduler::enter() {
    if (detail::sync_depth() > 0)
        throw std::logic_error("task operation inside synchronous routine");
    if (!current_) throw std::logic_error("task operation outside a running task");
    if (aborting_) throw_abort();
    if (current_->pending) throw Cancelled{std::exchange(current_->pending, nullptr)};
    return current_;
}

void Scheduler::throw_abort() const {
    if (!first_error_) throw std::logic_error("task cancelled");
    std::rethrow_exception(first_error_);
}

void Scheduler::emit(TaskId id, const std::string& event, const char* point, Position pos) {
    if (hit_ && point) hit_(point, pos);
    if (trace_) *trace_ << ("task=" + std::to_string(id) + " " + event + "\n");
}

void Scheduler::wake(Waiter* w) {
    w->parked = false;
    Task* t = w->task;
    t->blocked = nullptr;
    t->state = Task::State::Ready;
    ready_.push_back(t->id);
    emit(t->id, std::string("wake op=") + op_name(w->op));
}

// 새 자식이 살아 있는 동안 상위 스코프도 끝날 수 없다. 소속 스코프에서 부모 방향으로 생존 카운트를 전파한다.
Scheduler::Task* Scheduler::add_task(Routine<int> root, std::shared_ptr<Group> group) {
    auto t = std::make_unique<Task>();
    Task* raw = t.get();
    raw->id = next_id_++;
    raw->root = std::move(root);
    raw->resume = raw->root.handle();
    raw->group = std::move(group);
    raw->scope = raw->group;
    tasks_.emplace(raw->id, std::move(t));
    for (Group* g = raw->group.get(); g; g = g->parent.get()) ++g->live;
    return raw;
}

// child-first와 newest-first 순서에서는 새 자식이 더 오래된 준비 태스크보다 먼저 실행된다.
void Scheduler::queue_child(TaskId id) {
    if (child_first_ || newest_first_) ready_.push_front(id);
    else ready_.push_back(id);
}

Routine<int> Scheduler::spawn(std::shared_ptr<Group> group, Routine<int> child, Position pos) {
    Task* parent = enter();
    if (!group || !child) throw std::logic_error("spawn requires a group and a routine");
    Task* t = add_task(std::move(child), std::move(group));
    emit(parent->id, "spawn child=" + std::to_string(t->id), "task.spawn", pos);
    queue_child(t->id);
    if (child_first_ || can_switch()) co_await YieldAwaiter{this, parent};
    co_return 0;
}

// 디스패치 레인과 스코프의 결과 큐는 서로 독립적인 순서를 가진다.
Routine<int> Scheduler::spawn_job(std::shared_ptr<Group> group, Routine<int> child, Position pos,
                                  JobPriority priority, std::size_t capture_bytes,
                                  std::function<int()> kernel, bool allow_ahead) {
    Task* parent = enter();
    if (!group || (!child && !kernel)) throw std::logic_error("spawn_job requires a group and a callback");
    if (group->jobs.size() >= kJobLimit) {
        const auto message = "CPU job limit of " + std::to_string(kJobLimit) + " uncollected results in this scope";
        fail("job", pos, message.c_str());
    }
    if (job_workers_ && pool_jobs_ >= kJobLimit)
        fail_host("job", pos, "native CPU pool limit of 256 pending or running jobs");
    if (job_workers_ && capture_bytes > kPoolCaptureLimit - capture_bytes_)
        fail_host("job", pos, "native CPU pool capture limit of 64 MiB exceeded");
    if (!worker_priorities_.empty() && std::none_of(worker_priorities_.begin(), worker_priorities_.end(),
            [priority](const auto& order) { return std::find(order.begin(), order.end(), priority) != order.end(); })) {
        const auto name = job_priority_names.at(static_cast<unsigned>(priority));
        const auto message = "no native worker accepts CPU job priority " + std::string(name);
        fail_host("job", pos, message.c_str());
    }
    auto job = std::make_shared<JobResult>();
    std::shared_ptr<PoolTicket> ticket;
    if (kernel) {
        ticket = std::make_shared<PoolTicket>();
        ticket->kernel = std::move(kernel);
        ticket->allow_ahead = allow_ahead;
        ticket->submitted_at = pool_dispatched_;
        child = pooled_result();
    }
    Task* t = add_task(std::move(child), group);
    t->pooled = std::move(ticket);
    job->task = t->id;
    job->priority = priority;
    job->submitted_at = jobs_dispatched_;
    job->capture_bytes = capture_bytes;
    if (job_stats_) job->submitted_time = std::chrono::steady_clock::now();
    job->pos = pos;
    t->job = job;
    ++pool_jobs_;
    capture_bytes_ += capture_bytes;
    peak_pending_ = std::max(peak_pending_, ++waiting_jobs_);
    peak_bytes_ = std::max(peak_bytes_, capture_bytes_);
    group->jobs.push_back(std::move(job));
    emit(parent->id, "spawn-job child=" + std::to_string(t->id), "task.spawn-job", pos);
    pending_jobs_.at(static_cast<std::size_t>(priority)).push_back(t->id);
    refresh_ready_job();
    if (child_first_ || can_switch()) co_await YieldAwaiter{this, parent};
    co_return 0;
}

void Scheduler::refresh_ready_job() {
    JobChoice choice;
    for (const auto& lane : pending_jobs_) {
        if (lane.empty()) continue;
        const TaskId id = lane.front();
        const auto& job = *tasks_.at(id)->job;
        choice.consider(id, job.priority, jobs_dispatched_ - job.submitted_at);
    }
    const auto best = choice.id;
    if (best == ready_job_) return;
    if (ready_job_) {
        const auto slot = std::find(ready_.begin(), ready_.end(), *ready_job_);
        if (slot == ready_.end()) throw std::logic_error("missing ready CPU job");
        if (best) *slot = *best;
        else ready_.erase(slot);
    } else if (best) {
        ready_.push_back(*best);
    }
    ready_job_ = best;
}

// 이미 제출된 순수 커널을 위해 유휴 워커를 예약한다. 현재 논리 태스크의 결과만
// 소비되므로 차례보다 앞선 오류가 사용자 효과를 앞지를 수 없다.
Scheduler::Task* Scheduler::next_pool_job() {
    JobChoice choice;
    for (const auto& lane : pending_jobs_) {
        for (const TaskId id : lane) {
            Task& t = *tasks_.at(id);
            if (t.pooled && !t.pooled->dispatched) {
                choice.consider(id, t.job->priority, pool_dispatched_ - t.pooled->submitted_at);
                break;
            }
        }
    }
    if (!choice.id) return nullptr;
    Task* next = tasks_.at(*choice.id).get();
    return next->pooled->allow_ahead ? next : nullptr;
}

static auto kernel_callback(const std::shared_ptr<PoolTicket>& ticket, const std::shared_ptr<JobResult>& job,
                            ScheduleRun* schedule, bool measure, bool ordered_pool,
                            std::atomic<std::size_t>& waiting) {
    return [fn = std::exchange(ticket->kernel, {}), ticket, job, schedule, measure, ordered_pool,
            &waiting](CpuJobPool::Claim claim) {
        PoolExecution execution{ticket->stop, ticket->allow_ahead ? nullptr : schedule,
                                ticket->allow_ahead && ordered_pool, claim.worker};
        struct Restore {
            PoolExecution* previous;
            ~Restore() { active_job = previous; }
        } restore{std::exchange(active_job, &execution)};
        const bool first = !ordered_pool || !ticket->claim.order;
        if (ordered_pool && first) {
            ticket->claim = claim;
            --waiting;
        }
        if (first && measure) job->started_time = std::chrono::steady_clock::now();
        poll_pool_job();
        return fn();
    };
}

void Scheduler::dispatch_pool_job(Task& t) {
    auto callback = kernel_callback(t.pooled, t.job, choices_, job_stats_ != nullptr, false, waiting_jobs_);
    t.pooled->result = pool_->submit([fn = std::move(callback)] { return fn({}); });
    t.pooled->dispatched = true;
    ++reserved_workers_;
    ++pool_dispatched_;
    --waiting_jobs_;
}

// 워커에게 하나의 스냅숏을 보이게 한다. 순서가 있는(소멸을 수반할 수 있는) 커널은
// 자신의 논리적 차례에만 실행 자격을 얻는다. 독립 커널은 각 등급 안에서 FIFO를 유지한다.
void Scheduler::dispatch_by_worker_order(Task& selected) {
    std::vector<CpuJobPool::Job> jobs;
    std::vector<PoolTicket*> tickets;
    auto enqueue = [&](Task& t) {
        tickets.push_back(t.pooled.get());
        jobs.push_back({t.id, t.job->priority,
                        kernel_callback(t.pooled, t.job, choices_, job_stats_ != nullptr, true, waiting_jobs_)});
    };
    if (!selected.pooled->dispatched) enqueue(selected);
    for (const auto& lane : pending_jobs_) {
        for (const auto id : lane) {
            Task& t = *tasks_.at(id);
            if (t.pooled && !t.pooled->dispatched && t.pooled->allow_ahead) enqueue(t);
        }
    }
    auto futures = pool_->submit_prioritized(selected.id, std::move(jobs));
    for (std::size_t i = 0; i < tickets.size(); ++i) {
        tickets[i]->dispatched = true;
        tickets[i]->result = std::move(futures[i]);
    }
}

Routine<int> Scheduler::pooled_result() {
    Task& selected = *current_;
    if (!pool_) {
        try { pool_ = std::make_unique<CpuJobPool>(job_workers_, worker_priorities_); }
        catch (const std::system_error& error) {
            note_host_limit(HostLimit::CpuPool);
            throw Diagnostic{selected.job->pos, "E_RUNTIME", "cannot start CPU job pool: " + error.code().message()};
        }
    }
    if (!worker_priorities_.empty()) {
        dispatch_by_worker_order(selected);
        co_return selected.pooled->result.get();
    }
    // 커밋된 결과마다 슬롯 하나를 해제한다. 앞을 내다보기 전에 새 논리적 헤드를 먼저
    // 받아들여서 무한한 투기적 작업이 결코 헤드를 막을 수 없게 한다.
    if (!selected.pooled->dispatched) dispatch_pool_job(selected);
    while (reserved_workers_ < job_workers_) {
        auto* next = next_pool_job();
        if (!next) break;
        dispatch_pool_job(*next);
    }
    co_return selected.pooled->result.get();
}

void Scheduler::stop_pool_jobs() {
    if (!pool_) return;
    for (const auto& [id, t] : tasks_)
        if (t->pooled) t->pooled->stop.store(true, std::memory_order_release);
    pool_->cancel_pending();
}

// `group`의 가장 오래된 미수집 결과이며, 해당 작업이 아직 실행 중이면 그 작업을 기다린다.
// 결과는 오직 여기서 enter() 이후에만 큐를 떠난다. 취소된 수집은 아무것도 소비하지 않는다.
Routine<int> Scheduler::next_job(std::shared_ptr<Group> group, Position pos) {
    if (!group) throw std::logic_error("next_job requires a group");
    if (can_switch()) co_await YieldAwaiter{this, current_};
    for (;;) {
        // 깨어남은 가장 오래된 작업이 끝났음을 뜻한다. 다른 수집자가 먼저 가져갔을 수도 있다.
        co_await Waiter(this, Op::Collect, pos, nullptr, group.get(), 0);
        if (group->jobs.empty() || !group->jobs.front()->value) continue;
        const std::shared_ptr<JobResult> job = std::move(group->jobs.front());
        group->jobs.pop_front();
        emit(current_->id, "collect child=" + std::to_string(job->task), "task.collect", pos);
        co_return *job->value;
    }
}

Routine<int> Scheduler::join(std::shared_ptr<Group> group, Position pos) {
    if (!group) throw std::logic_error("join requires a group");
    if (can_switch()) co_await YieldAwaiter{this, current_};
    co_await Waiter(this, Op::Join, pos, nullptr, group.get(), 0);
    co_return 0;
}

Routine<int> Scheduler::send(std::shared_ptr<Channel> channel, std::int32_t value, Position pos) {
    co_return co_await send_payload(std::move(channel), ChannelPayload{value, {}}, pos);
}

Routine<int> Scheduler::receive(std::shared_ptr<Channel> channel, Position pos) {
    ChannelPayload payload = co_await receive_payload(std::move(channel), pos);
    co_return payload.scalar;
}

Routine<int> Scheduler::send_payload(std::shared_ptr<Channel> channel, ChannelPayload value, Position pos) {
    if (!channel) throw std::logic_error("send requires a channel");
    if (can_switch()) co_await YieldAwaiter{this, current_};
    co_await Waiter(this, Op::Send, pos, channel.get(), nullptr, 0, std::move(value));
    co_return 0;
}

Routine<ChannelPayload> Scheduler::receive_payload(std::shared_ptr<Channel> channel, Position pos) {
    if (!channel) throw std::logic_error("receive requires a channel");
    if (can_switch()) co_await YieldAwaiter{this, current_};
    ChannelPayload out{};
    co_await Waiter(this, Op::Receive, pos, channel.get(), nullptr, 0, {}, &out);
    co_return out;
}

std::int32_t Scheduler::now() const { return now_; }

Routine<int> Scheduler::load(AtomicI32& cell, Position pos, bool synchronous) {
    if (!current_) throw std::logic_error("atomic load outside a running task");
    if (!synchronous && can_switch()) co_await YieldAwaiter{this, current_};
    const auto value = cell.value_.load(std::memory_order_seq_cst);
    emit(current_->id, "seqcst-load", "task.seqcst-load", pos);
    co_return value;
}

// 비동기 저장은 먼저 양보할 수 있어 커밋 전에 다른 작업이 끼어들 수 있다.
Routine<int> Scheduler::store(AtomicI32& cell, std::int32_t value, Position pos, bool synchronous,
                              std::optional<std::int32_t>* previous) {
    if (!current_) throw std::logic_error("atomic store outside a running task");
    if (!synchronous && can_switch()) co_await YieldAwaiter{this, current_};
    // 저장은 코디네이터만 커밋한다. 양보가 있다면 그 이후인 커밋 시점에 관측한다.
    // 취소된 요청은 결코 이전 값을 제공하지 않는다.
    if (previous) *previous = cell.value_.load(std::memory_order_relaxed);
    cell.value_.store(value, std::memory_order_seq_cst);
    emit(current_->id, "seqcst-store", "task.seqcst-store", pos);
    co_return 0;
}

Routine<int> Scheduler::sleep_until(std::int32_t tick, Position pos) {
    if (tick < 0) fail("clock", pos, "timer tick must be nonnegative");
    if (can_switch()) co_await YieldAwaiter{this, current_};
    co_await Waiter(this, Op::Sleep, pos, nullptr, nullptr, tick);
    co_return 0;
}

Routine<live_io::Result> Scheduler::live_io_call(
    live_io::Op op, live_io::Scalars scalars, live_io::Resources resources,
    std::string text, std::string extra) {
    enter();
    auto state = live_io::start_async(op, scalars, resources, text, extra);
    std::int32_t status = 0;
    for (;;) {
        auto step = state->advance(status);
        if (step.done) co_return std::move(step.result);
        const IoInterest interest = step.wait_write ? IoInterest::Write : IoInterest::Read;
        status = co_await IoWaiter(this, step.wait_fd, interest, step.deadline);
    }
}

std::shared_ptr<Group> Scheduler::open_scope(std::optional<std::int32_t> deadline, Position pos) {
    if (deadline && *deadline < 0)
        fail("clock", pos, "timer tick must be nonnegative");
    Task* t = enter();
    auto g = std::make_shared<Group>();
    g->parent = t->scope;
    g->owner = t->id;
    t->scope = g;
    if (deadline) {
        g->deadline = *deadline;
        g->deadline_pos = pos;
        emit(t->id, "timer op=deadline tick=" + std::to_string(*deadline), "task.timer", pos);
        if (*deadline <= now_) { // 이미 기한이 지났다: 본문을 실행하면 안 된다
            g->expired = true;
            emit(t->id, "cancel tick=" + std::to_string(now_), "task.cancel", pos);
        } else {
            g->timer = ++timer_seq_;
            timers_.emplace(TimerKey{*deadline, TimerKind::Deadline, g->timer}, Timer{g, nullptr});
        }
    }
    return g;
}

void Scheduler::leave_scope(const std::shared_ptr<Group>& g) noexcept {
    if (!g) return;
    g->jobs.clear(); // 미수집 결과는 해제된다. 아직 실행 중인 작업은 자기 슬롯을 유지한다.
    if (g->timer) {
        timers_.erase(TimerKey{g->deadline, TimerKind::Deadline, g->timer});
        g->timer = 0;
    }
    auto it = tasks_.find(g->owner);
    if (it == tasks_.end()) return;
    Task* t = it->second.get();
    if (contains(g.get(), t->scope.get())) t->scope = g->parent;
}

// 태스크의 프레임을 파괴하고(대기 중인 웨이터는 스스로 연결을 끊는다), 그다음 그룹 슬롯을 해제한다.
void Scheduler::retire(TaskId id) {
    auto it = tasks_.find(id);
    if (it == tasks_.end()) return;
    std::unique_ptr<Task> t = std::move(it->second);
    tasks_.erase(it);
    if (t->job) {
        if (t->pooled && t->pooled->dispatched) {
            if (t->pooled->result.valid()) {
                t->pooled->stop.store(true, std::memory_order_release);
                if (pool_ && !worker_priorities_.empty()) pool_->cancel_queued(id);
                t->pooled->result.wait();
            }
            if (worker_priorities_.empty()) {
                --reserved_workers_;
            } else if (t->pooled->claim.order == 0) {
                --waiting_jobs_; // 어떤 워커도 콜백을 가져가기 전에 취소되었다.
            } else if (job_stats_) {
                const auto claim = t->pooled->claim;
                *job_stats_ << "job-claim task=" << id << " worker=" << (claim.worker + 1)
                            << " priority=" << job_priority_names.at(static_cast<unsigned>(t->job->priority))
                            << " order=" << claim.order << '\n';
            }
        } else if (t->pooled || !t->started) {
            --waiting_jobs_;
        }
        --pool_jobs_;
        capture_bytes_ -= t->job->capture_bytes;
    }
    if (!aborting_ && t->job && !t->started) {
        std::erase(pending_jobs_.at(static_cast<std::size_t>(t->job->priority)), id);
        refresh_ready_job();
    }
    t->root.reset();
    t->scope.reset();
    t->pending.reset();
    if (std::shared_ptr<Group> g = std::move(t->group)) {
        for (Group* p = g.get(); p; p = p->parent.get()) {
            if (--p->live == 0 && !aborting_) {
                std::deque<Waiter*> joiners = std::move(p->joiners);
                p->joiners.clear();
                for (Waiter* w : joiners) wake(w);
            }
        }
    }
}

void Scheduler::finish(Task* t, int& main_result) {
    int result = 0;
    try {
        result = t->root.result();
        if (t->id == 0) main_result = result;
    } catch (const Halt& halt) {
        first_error_ = std::make_exception_ptr(halt.diagnostic);
        clear_tasks();
        return;
    } catch (const Cancelled&) { // 지역 취소는 이 태스크만 끝낸다
        emit(t->id, "finish reason=cancel");
        retire(t->id);
        return;
    } catch (...) {
        begin_abort(std::current_exception());
        retire(t->id);
        return;
    }
    emit(t->id, "finish");
    if (t->job) complete_job(*t, result);
    retire(t->id);
}

// 정상 반환만 슬롯을 채운다. 패닉은 누가 수집하든 말든 실행을 중단시킨다.
// 수집자는 가장 오래된 미수집 작업만 기다리므로 그보다 먼저 끝난 작업은 아무도 깨우지 않는다.
void Scheduler::complete_job(Task& t, std::int32_t value) {
    t.job->value = value;
    if (job_stats_) {
        const auto delay = std::chrono::duration_cast<std::chrono::nanoseconds>(t.job->started_time - t.job->submitted_time);
        *job_stats_ << "job-sample task=" << t.id << " priority=" << job_priority_names.at(static_cast<unsigned>(t.job->priority))
                    << " wait-ns=" << delay.count() << '\n';
    }
    Group& g = *t.group;
    if (aborting_ || g.jobs.empty() || g.jobs.front() != t.job) return;
    std::deque<Waiter*> collectors = std::move(g.collectors);
    g.collectors.clear();
    for (Waiter* w : collectors) wake(w);
}

// 첫 전역 패닉: 한 번도 폴링되지 않은 태스크는 실행 없이 파괴된다. 시작된 모든 태스크는
// id 순서로 다시 스케줄되며 대기 중인 await가 원래 오류를 전파한다.
void Scheduler::begin_abort(std::exception_ptr error) {
    if (aborting_) return;
    aborting_ = true;
    first_error_ = error;
    stop_pool_jobs();
    ready_job_.reset();
    ready_.clear();
    for (auto it = tasks_.begin(); it != tasks_.end();) {
        Task* t = (it++)->second.get(); // retire가 이 태스크를 지울 수 있다
        const TaskId id = t->id;
        if (!t->started) {
            retire(id);
            continue;
        }
        if (t->state == Task::State::Blocked && t->blocked) {
            Waiter* w = t->blocked;
            w->unlink();
            emit(id, std::string("wake op=") + op_name(w->op) + " reason=abort");
        }
        if (t->state == Task::State::Blocked && t->io_blocked) {
            t->io_blocked->unlink();
        }
        t->blocked = nullptr;
        t->io_blocked = nullptr;
        t->state = Task::State::Ready;
        if (t->resume) ready_.push_back(id);
    }
}

// 가장 먼저 막힌 채널 연산을 보고하고(join과 collect는 다른 연산을 기다리기만 한다),
// 없으면 가장 이른 join 또는 collect를 보고한다.
// 모든 태스크가 막히면 대기 종류와 등록 순서를 바탕으로 대표 위치를 고른다. 같은 실행을 재현하면 같은 진단 위치가 나온다.
void Scheduler::deadlock() {
    Task* pick = nullptr;
    for (auto& entry : tasks_) {
        Task* t = entry.second.get();
        if (t->state != Task::State::Blocked || !t->blocked) continue;
        if (!pick) {
            pick = t;
            continue;
        }
        bool chan = !waits_on_tasks(t->blocked->op), pchan = !waits_on_tasks(pick->blocked->op);
        if ((chan && !pchan) || (chan == pchan && t->block_seq < pick->block_seq)) pick = t;
    }
    std::size_t blocked = 0;
    for (auto& entry : tasks_)
        if (entry.second->state == Task::State::Blocked) ++blocked;
    Diagnostic d{main_pos_, "E_RUNTIME", "task deadlock: no runnable task"};
    if (pick) {
        d.pos = pick->blocked->pos;
        d.message = "task deadlock: task " + std::to_string(pick->id) + " blocked on " +
                    op_name(pick->blocked->op) + " (" + std::to_string(blocked) +
                    " task(s) blocked)";
        if (pick->panic) pick->panic("deadlock", d.pos);
    }
    begin_abort(std::make_exception_ptr(d));
}

void Scheduler::observe_panics(TaskPanic observer) {
    current_->panic = std::move(observer);
}

void Scheduler::fail(const char* kind, Position pos, const char* message) {
    if (current_ && current_->panic) current_->panic(kind, pos);
    throw Diagnostic{pos, "E_RUNTIME", message};
}

void Scheduler::fail_host(const char* kind, Position pos, const char* message) {
    note_host_limit(HostLimit::CpuPool);
    fail(kind, pos, message);
}

void Scheduler::clear_tasks() {
    aborting_ = true; // 해체하는 동안 깨우기를 억제한다
    stop_pool_jobs();
    pool_.reset(); // 태스크와 이를 둘러싼 그룹을 파괴하기 전에 승인된 콜백을 합류시킨다.
    ready_.clear();
    for (auto& lane : pending_jobs_) lane.clear();
    ready_job_.reset();
    while (!tasks_.empty()) retire(std::prev(tasks_.end())->first);
    io_reactor_.reset();
}

// sleep은 등록되어 있는 동안 유효하다. deadline은 스코프가 열려 있고, 아직 만료되지 않았으며,
// 만료된 스코프 안에 있지 않고(바깥 취소가 우선한다) 소유 태스크가 아직 존재할 때만 유효하다.
bool Scheduler::timer_live(const Timer& e) const {
    if (e.waiter) return true;
    std::shared_ptr<Group> g = e.group.lock();
    return g && g->timer && !chain_expired(g.get()) && tasks_.contains(g->owner);
}

// 큐가 비어 있다: 가장 이른 유효 타이머로 건너뛰고 기한이 된 모든 것을 키 순서대로 발화한다.
bool Scheduler::advance_clock() {
    while (!timers_.empty() && !timer_live(timers_.begin()->second)) timers_.erase(timers_.begin());
    if (timers_.empty()) return false;
    const std::int32_t tick = timers_.begin()->first.tick;
    if (tick > now_) {
        if (tape_) tape_->clock(tick);
        now_ = tick;
        if (trace_) *trace_ << ("clock tick=" + std::to_string(now_) + "\n");
    }
    while (!timers_.empty() && timers_.begin()->first.tick <= now_) {
        auto it = timers_.begin();
        Timer e = it->second;
        timers_.erase(it);
        if (!timer_live(e)) continue;
        if (e.waiter) wake(e.waiter);
        else expire(e.group.lock());
    }
    return true;
}

// `g`의 deadline이 발화했다: 활성 스코프가 `g` 안에 있는 모든 태스크를 취소한다.
void Scheduler::expire(const std::shared_ptr<Group>& g) {
    g->expired = true;
    g->timer = 0;
    emit(g->owner, "cancel tick=" + std::to_string(now_), "task.cancel", g->deadline_pos);
    for (auto it = tasks_.begin(); it != tasks_.end();) {
        Task* t = (it++)->second.get();
        if (!contains(g.get(), t->scope.get())) continue;
        if (!t->started) {
            retire(t->id);
            continue;
        }
        if (!t->pending || !contains(t->pending.get(), g.get())) t->pending = g; // 바깥이 우선한다
        if (t->state == Task::State::Blocked && t->blocked) {
            Waiter* w = t->blocked;
            w->unlink();
            t->state = Task::State::Ready;
            ready_.push_back(t->id);
            emit(t->id, std::string("wake op=") + op_name(w->op) + " reason=cancel");
        } else if (t->state == Task::State::Blocked && t->io_blocked) {
            t->io_blocked->unlink();
            t->state = Task::State::Ready;
            ready_.push_back(t->id);
        }
        // 준비된 태스크는 await가 재개되자마자 보류된 취소를 받는다.
    }
}

bool Scheduler::can_switch() const {
    return choices_ && !ready_.empty() && !aborting_ && detail::sync_depth() == 0;
}

Scheduler::TaskId Scheduler::take_ready() {
    auto pick = ready_.begin();
    if (choices_ && !aborting_ && ready_.size() > 1) {
        std::vector<TaskId> candidates(ready_.begin(), ready_.end());
        std::sort(candidates.begin(), candidates.end());
        const auto id = choices_->choose(candidates);
        pick = std::find(ready_.begin(), ready_.end(), id);
    }
    if (tape_ && ready_.size() > 1) {
        const auto selected = tape_->dispatch(ready_, *pick);
        if (*pick != selected) pick = std::find(ready_.begin(), ready_.end(), selected);
    }
    const auto id = *pick;
    ready_.erase(pick);
    return id;
}

// 한 실행의 태스크 ID와 가상 시각, 대기열을 초기화한다. 앞선 실행의 상태가 다음 스케줄 탐색에 섞이지 않게 한다.
int Scheduler::run(Routine<int> main, Position main_pos, std::int32_t initial_tick) {
    if (running_) throw std::logic_error("scheduler is already running");
    if (!main) throw std::logic_error("run requires a routine");
    running_ = true;
    aborting_ = false;
    first_error_ = nullptr;
    next_id_ = 0;
    jobs_dispatched_ = 0;
    pool_dispatched_ = 0;
    peak_pending_ = peak_bytes_ = 0;
    seq_ = 0;
    now_ = initial_tick;
    timer_seq_ = 0;
    timers_.clear();
    main_pos_ = main_pos;
    ready_.push_back(add_task(std::move(main), nullptr)->id);
    int main_result = 0;

    while (!tasks_.empty()) {
        if (io_reactor_ && io_reactor_->has_pending()) {
            io_reactor_->poll_once(0);
        }
        if (ready_.empty()) {
            if (aborting_) break; // 중단하는 동안에는 아무것도 막힐 수 없다. 방어적 처리다
            if (io_reactor_ && io_reactor_->has_pending()) {
                io_reactor_->poll_once(timers_.empty() ? 50 : 5);
                if (!ready_.empty()) continue;
                if (timers_.empty()) continue;
            }
            if (advance_clock()) continue;
            if (io_reactor_ && io_reactor_->has_pending()) continue;
            deadlock();
            continue;
        }
        const TaskId id = take_ready();
        auto it = tasks_.find(id);
        if (it == tasks_.end()) continue;
        Task* t = it->second.get();
        if (t->state != Task::State::Ready || !t->resume) continue;
        if (ready_job_ == id) {
            auto level = static_cast<std::size_t>(t->job->priority);
            pending_jobs_.at(level).pop_front();
            ready_job_.reset();
            ++jobs_dispatched_;
            emit(id, "job-start priority=" + std::string(job_priority_names.at(level)), "task.job-start", t->job->pos);
            if (!t->pooled) {
                --waiting_jobs_;
                if (job_stats_) t->job->started_time = std::chrono::steady_clock::now();
            }
            refresh_ready_job();
        }
        t->state = Task::State::Running;
        t->started = true;
        current_ = t;
        detail::resume_chain(std::exchange(t->resume, {}));
        current_ = nullptr;
        if (t->root.done()) {
            finish(t, main_result);
        } else if (t->state == Task::State::Running) {
            retire(id);
            begin_abort(std::make_exception_ptr(
                std::logic_error("task suspended outside the scheduler")));
        }
    }
    if (job_stats_) {
        auto dispatched = pool_ ? pool_dispatched_ : jobs_dispatched_;
        if (pool_ && !worker_priorities_.empty()) dispatched = pool_->claims();
        *job_stats_ << "job-pool workers=" << (pool_ ? job_workers_ : 0) << " dispatched=" << dispatched
                    << " peak-active=" << (pool_ ? pool_->peak_active() : (jobs_dispatched_ ? 1 : 0))
                    << " peak-pending=" << peak_pending_ << " peak-capture-bytes=" << peak_bytes_ << '\n';
    }
    clear_tasks();
    timers_.clear();
    running_ = false;
    if (first_error_) {
        try { std::rethrow_exception(first_error_); }
        catch (const Diagnostic&) {
            if (choices_) choices_->finish();
            throw;
        }
    }
    if (choices_) choices_->finish();
    return main_result;
}

} // namespace salus::coop
