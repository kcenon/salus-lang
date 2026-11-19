#include "scheduler.hpp"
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

// Joins and collects only wait for other tasks to finish.
static bool waits_on_tasks(Op op) { return op == Op::Join || op == Op::Collect; }

// True when `outer` is `inner` or one of its enclosing scopes.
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

struct Scheduler::Task {
    enum class State { Ready, Running, Blocked };
    TaskId id = 0;
    Routine<int> root;               // owns the whole frame chain of the task
    std::shared_ptr<Group> group;    // spawn group (null for the root task); keeps its chain alive
    std::shared_ptr<Group> scope;    // innermost active scope (starts at the spawn group)
    std::shared_ptr<Group> pending;  // undelivered local cancellation target
    std::coroutine_handle<> resume;  // next point to resume (root start, parked leaf or yield)
    State state = State::Ready;
    bool started = false;
    TaskPanic panic;
    Waiter* blocked = nullptr;
    std::uint64_t block_seq = 0;
    std::shared_ptr<JobResult> job;  // result slot of a CPU job, filled by finish()
};

// Leaf awaiter living inside the frame of a send/receive/join/sleep/collect routine.
struct Waiter {
    Scheduler* s;
    Op op;
    Position pos;
    Channel* ch;
    Group* group;
    std::int32_t value; // payload, or the wake tick for Op::Sleep
    Scheduler::Task* task = nullptr;
    Scheduler::TimerKey key{};
    bool parked = false;
    bool suspended = false;

    Waiter(Scheduler* s_, Op op_, Position pos_, Channel* ch_, Group* g_, std::int32_t v_)
        : s(s_), op(op_), pos(pos_), ch(ch_), group(g_), value(v_) {}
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
        else if (op == Op::Collect) { // after enter(): a cancelled collect never panics
            if (group->jobs.empty()) s->fail("job", pos, "no CPU job to collect in this scope");
            ready = group->jobs.front()->value.has_value();
        } else ready = group->live == 0;
        s->emit(task->id, std::string(ready ? "await-ready op=" : "await-suspend op=") + op_name(op),
                ready ? "task.await-ready" : "task.await-suspend", pos);
        if (!ready) return false;
        if (op == Op::Send) {
            if (!ch->receivers.empty()) { // direct handoff to the oldest receiver
                Waiter* r = ch->receivers.front();
                ch->receivers.pop_front();
                r->value = value;
                s->emit(task->id, "send", "task.send", pos);
                s->wake(r);
            } else {
                ch->buffer.push_back(value);
                s->emit(task->id, "send", "task.send", pos);
            }
        } else if (op == Op::Receive) {
            value = ch->buffer.front();
            ch->buffer.pop_front();
            s->emit(task->id, "receive", "task.receive", pos);
            if (!ch->senders.empty()) { // admit the oldest blocked sender's value, in order
                Waiter* w = ch->senders.front();
                ch->senders.pop_front();
                ch->buffer.push_back(w->value);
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
        s->enter(); // Check again even if a different operation already woke this task.
        if (op == Op::Join) s->emit(task->id, "join", "task.scope-join", pos);
        if (op == Op::Receive && suspended) s->emit(task->id, "receive", "task.receive", pos);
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

Channel::Channel(std::int32_t positive_capacity) : capacity(positive_capacity) {
    if (positive_capacity <= 0) throw std::invalid_argument("channel capacity must be positive");
}

Scheduler::Scheduler(const RunOptions& options, TaskHit hit)
    : child_first_(options.child_first), newest_first_(options.newest_first), choices_(options.choices), tape_(options.tape),
      trace_(options.task_trace), hit_(std::move(hit)) {}

Scheduler::~Scheduler() {
    clear_tasks();
    timers_.clear();
}

// Every suspension point: global abort outranks a pending local cancellation.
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

// A new child runs ahead of older ready tasks under the child-first and newest-first orders.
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

// The dispatch lanes and the scope's result queue have independent orders.
Routine<int> Scheduler::spawn_job(std::shared_ptr<Group> group, Routine<int> child, Position pos,
                                  JobPriority priority) {
    Task* parent = enter();
    if (!group || !child) throw std::logic_error("spawn_job requires a group and a routine");
    if (group->jobs.size() >= kJobLimit) {
        const auto message = "CPU job limit of " + std::to_string(kJobLimit) + " uncollected results in this scope";
        fail("job", pos, message.c_str());
    }
    auto job = std::make_shared<JobResult>();
    Task* t = add_task(std::move(child), group);
    job->task = t->id;
    job->priority = priority;
    job->submitted_at = jobs_dispatched_;
    job->pos = pos;
    t->job = job;
    group->jobs.push_back(std::move(job));
    emit(parent->id, "spawn-job child=" + std::to_string(t->id), "task.spawn-job", pos);
    pending_jobs_.at(static_cast<std::size_t>(priority)).push_back(t->id);
    refresh_ready_job();
    if (child_first_ || can_switch()) co_await YieldAwaiter{this, parent};
    co_return 0;
}

void Scheduler::refresh_ready_job() {
    constexpr std::uint64_t starts_per_promotion = 8;
    std::optional<TaskId> best;
    std::uint64_t best_rank = 0;
    for (std::size_t level = 0; level < pending_jobs_.size(); ++level) {
        const auto& lane = pending_jobs_[level];
        if (lane.empty()) continue;
        const TaskId id = lane.front();
        const auto age = (jobs_dispatched_ - tasks_.at(id)->job->submitted_at) / starts_per_promotion;
        const auto rank = std::min<std::uint64_t>(static_cast<unsigned>(JobPriority::High), level + age);
        if (!best || rank > best_rank || (rank == best_rank && id < *best)) {
            best = id;
            best_rank = rank;
        }
    }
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

// The oldest uncollected result of `group`, waiting for that job if it is still running.
// A result leaves the queue only here, after enter(): a cancelled collect consumes nothing.
Routine<int> Scheduler::next_job(std::shared_ptr<Group> group, Position pos) {
    if (!group) throw std::logic_error("next_job requires a group");
    if (can_switch()) co_await YieldAwaiter{this, current_};
    for (;;) {
        // A wake-up means the oldest job finished; another collector may have taken it first.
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
    if (!channel) throw std::logic_error("send requires a channel");
    if (can_switch()) co_await YieldAwaiter{this, current_};
    co_await Waiter(this, Op::Send, pos, channel.get(), nullptr, value);
    co_return 0;
}

Routine<int> Scheduler::receive(std::shared_ptr<Channel> channel, Position pos) {
    if (!channel) throw std::logic_error("receive requires a channel");
    if (can_switch()) co_await YieldAwaiter{this, current_};
    std::int32_t v = co_await Waiter(this, Op::Receive, pos, channel.get(), nullptr, 0);
    co_return v;
}

std::int32_t Scheduler::now() const { return now_; }

Routine<int> Scheduler::load(AtomicI32& cell, Position pos, bool synchronous) {
    if (!current_) throw std::logic_error("atomic load outside a running task");
    if (!synchronous && can_switch()) co_await YieldAwaiter{this, current_};
    const auto value = cell.value_.load(std::memory_order_seq_cst);
    emit(current_->id, "seqcst-load", "task.seqcst-load", pos);
    co_return value;
}

Routine<int> Scheduler::store(AtomicI32& cell, std::int32_t value, Position pos, bool synchronous,
                              std::optional<std::int32_t>* previous) {
    if (!current_) throw std::logic_error("atomic store outside a running task");
    if (!synchronous && can_switch()) co_await YieldAwaiter{this, current_};
    // Only the coordinator commits stores. Observe at the commit, after any
    // yield; a cancelled request never supplies a previous value.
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
        if (*deadline <= now_) { // already due: the body must not run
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
    g->jobs.clear(); // Uncollected results are released; a still-running job keeps its own slot.
    if (g->timer) {
        timers_.erase(TimerKey{g->deadline, TimerKind::Deadline, g->timer});
        g->timer = 0;
    }
    auto it = tasks_.find(g->owner);
    if (it == tasks_.end()) return;
    Task* t = it->second.get();
    if (contains(g.get(), t->scope.get())) t->scope = g->parent;
}

// Destroy a task's frames (parked waiters unlink themselves), then release its group slots.
void Scheduler::retire(TaskId id) {
    auto it = tasks_.find(id);
    if (it == tasks_.end()) return;
    std::unique_ptr<Task> t = std::move(it->second);
    tasks_.erase(it);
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
    } catch (const Cancelled&) { // local cancellation ends only this task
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

// Only a normal return fills the slot; a panic aborts the run whether or not anyone collects.
// Collectors wait for the oldest uncollected job only, so a job finishing ahead of it wakes no one.
void Scheduler::complete_job(Task& t, std::int32_t value) {
    t.job->value = value;
    Group& g = *t.group;
    if (aborting_ || g.jobs.empty() || g.jobs.front() != t.job) return;
    std::deque<Waiter*> collectors = std::move(g.collectors);
    g.collectors.clear();
    for (Waiter* w : collectors) wake(w);
}

// First global panic: never-polled tasks are destroyed without running; every started task is
// rescheduled in id order and its pending await propagates the original error.
void Scheduler::begin_abort(std::exception_ptr error) {
    if (aborting_) return;
    aborting_ = true;
    first_error_ = error;
    ready_.clear();
    for (auto it = tasks_.begin(); it != tasks_.end();) {
        Task* t = (it++)->second.get(); // retire may erase this task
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
        t->blocked = nullptr;
        t->state = Task::State::Ready;
        if (t->resume) ready_.push_back(id);
    }
}

// Report the earliest-blocked channel operation (joins and collects only wait on others),
// else the earliest join or collect.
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

void Scheduler::clear_tasks() {
    aborting_ = true; // suppress wakes while tearing down
    ready_.clear();
    for (auto& lane : pending_jobs_) lane.clear();
    ready_job_.reset();
    while (!tasks_.empty()) retire(std::prev(tasks_.end())->first);
}

// A sleep is live while registered; a deadline only while its scope is open, not yet expired,
// not inside an expired scope (outer cancellation wins) and its owner task still exists.
bool Scheduler::timer_live(const Timer& e) const {
    if (e.waiter) return true;
    std::shared_ptr<Group> g = e.group.lock();
    return g && g->timer && !chain_expired(g.get()) && tasks_.contains(g->owner);
}

// Queues are empty: jump to the earliest live timer and fire everything due, in key order.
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

// Deadline of `g` fired: cancel every task whose active scope lies inside `g`.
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
        if (!t->pending || !contains(t->pending.get(), g.get())) t->pending = g; // outer wins
        if (t->state == Task::State::Blocked && t->blocked) {
            Waiter* w = t->blocked;
            w->unlink();
            t->state = Task::State::Ready;
            ready_.push_back(t->id);
            emit(t->id, std::string("wake op=") + op_name(w->op) + " reason=cancel");
        }
        // Ready tasks receive the pending cancellation as soon as their await resumes.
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

int Scheduler::run(Routine<int> main, Position main_pos, std::int32_t initial_tick) {
    if (running_) throw std::logic_error("scheduler is already running");
    if (!main) throw std::logic_error("run requires a routine");
    running_ = true;
    aborting_ = false;
    first_error_ = nullptr;
    next_id_ = 0;
    jobs_dispatched_ = 0;
    seq_ = 0;
    now_ = initial_tick;
    timer_seq_ = 0;
    timers_.clear();
    main_pos_ = main_pos;
    ready_.push_back(add_task(std::move(main), nullptr)->id);
    int main_result = 0;

    while (!tasks_.empty()) {
        if (ready_.empty()) {
            if (aborting_) break; // nothing can block while aborting; defensive
            if (advance_clock()) continue;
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
