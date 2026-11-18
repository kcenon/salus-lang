#include "scheduler.hpp"

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <utility>

namespace salus::coop {

enum class Op { Send, Receive, Join };

static const char* op_name(Op op) {
    switch (op) {
    case Op::Send: return "send";
    case Op::Receive: return "receive";
    case Op::Join: return "join";
    }
    return "?";
}

struct Scheduler::Task {
    enum class State { Ready, Running, Blocked };
    TaskId id = 0;
    Routine<int> root;               // owns the whole frame chain of the task
    std::shared_ptr<Group> group;    // null for the root task
    std::coroutine_handle<> resume;  // next point to resume (root start, parked leaf or yield)
    State state = State::Ready;
    bool started = false;
    Waiter* blocked = nullptr;
    std::uint64_t block_seq = 0;
};

// Leaf awaiter living inside the frame of a send/receive/join routine.
struct Waiter {
    Scheduler* s;
    Op op;
    Position pos;
    Channel* ch;
    Group* group;
    std::int32_t value;
    Scheduler::Task* task = nullptr;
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
        return group->joiners;
    }
    void unlink() {
        auto& l = list();
        l.erase(std::remove(l.begin(), l.end(), this), l.end());
        parked = false;
        if (task && task->blocked == this) task->blocked = nullptr;
    }

    bool await_ready() {
        task = s->enter();
        bool ready;
        if (op == Op::Send) ready = ch->buffer.size() < static_cast<std::size_t>(ch->capacity);
        else if (op == Op::Receive) ready = !ch->buffer.empty();
        else ready = group->live == 0;
        s->emit(task->id, std::string(ready ? "await-ready op=" : "await-suspend op=") + op_name(op));
        if (!ready) return false;
        if (op == Op::Send) {
            if (!ch->receivers.empty()) { // direct handoff to the oldest receiver
                Waiter* r = ch->receivers.front();
                ch->receivers.pop_front();
                r->value = value;
                s->emit(task->id, "send");
                s->wake(r);
            } else {
                ch->buffer.push_back(value);
                s->emit(task->id, "send");
            }
        } else if (op == Op::Receive) {
            value = ch->buffer.front();
            ch->buffer.pop_front();
            s->emit(task->id, "receive");
            if (!ch->senders.empty()) { // admit the oldest blocked sender's value, in order
                Waiter* w = ch->senders.front();
                ch->senders.pop_front();
                ch->buffer.push_back(w->value);
                s->emit(w->task->id, "send");
                s->wake(w);
            }
        }
        return true;
    }

    void await_suspend(std::coroutine_handle<> h) {
        list().push_back(this);
        parked = true;
        suspended = true;
        task->resume = h;
        task->state = Scheduler::Task::State::Blocked;
        task->blocked = this;
        task->block_seq = ++s->seq_;
    }

    std::int32_t await_resume() {
        if (s->aborting_) s->throw_abort();
        if (op == Op::Join || (op == Op::Receive && suspended)) s->emit(task->id, op_name(op));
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
        if (s->aborting_) s->throw_abort();
    }
};

Channel::Channel(std::int32_t positive_capacity) : capacity(positive_capacity) {
    if (positive_capacity <= 0) throw std::invalid_argument("channel capacity must be positive");
}

Scheduler::Scheduler(bool child_first, std::ostream* optional_trace)
    : child_first_(child_first), trace_(optional_trace) {}

Scheduler::~Scheduler() { clear_tasks(); }

Scheduler::Task* Scheduler::enter() {
    if (detail::sync_depth() > 0)
        throw std::logic_error("task operation inside synchronous routine");
    if (!current_) throw std::logic_error("task operation outside a running task");
    if (aborting_) throw_abort();
    return current_;
}

void Scheduler::throw_abort() const {
    if (!first_error_) throw std::logic_error("task cancelled");
    std::rethrow_exception(first_error_);
}

void Scheduler::emit(TaskId id, const std::string& event) {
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
    tasks_.emplace(raw->id, std::move(t));
    if (raw->group) ++raw->group->live;
    return raw;
}

Routine<int> Scheduler::spawn(std::shared_ptr<Group> group, Routine<int> child, Position pos) {
    (void)pos;
    Task* parent = enter();
    if (!group || !child) throw std::logic_error("spawn requires a group and a routine");
    Task* t = add_task(std::move(child), std::move(group));
    emit(parent->id, "spawn child=" + std::to_string(t->id));
    if (child_first_) {
        ready_.push_front(t->id);
        co_await YieldAwaiter{this, parent};
    } else {
        ready_.push_back(t->id);
    }
    co_return 0;
}

Routine<int> Scheduler::join(std::shared_ptr<Group> group, Position pos) {
    if (!group) throw std::logic_error("join requires a group");
    co_await Waiter(this, Op::Join, pos, nullptr, group.get(), 0);
    co_return 0;
}

Routine<int> Scheduler::send(std::shared_ptr<Channel> channel, std::int32_t value, Position pos) {
    if (!channel) throw std::logic_error("send requires a channel");
    co_await Waiter(this, Op::Send, pos, channel.get(), nullptr, value);
    co_return 0;
}

Routine<int> Scheduler::receive(std::shared_ptr<Channel> channel, Position pos) {
    if (!channel) throw std::logic_error("receive requires a channel");
    std::int32_t v = co_await Waiter(this, Op::Receive, pos, channel.get(), nullptr, 0);
    co_return v;
}

// Destroy a task's frames (parked waiters unlink themselves), then release its group slot.
void Scheduler::retire(TaskId id) {
    auto it = tasks_.find(id);
    if (it == tasks_.end()) return;
    std::unique_ptr<Task> t = std::move(it->second);
    tasks_.erase(it);
    t->root.reset();
    if (std::shared_ptr<Group> g = std::move(t->group)) {
        if (--g->live == 0 && !aborting_) {
            std::deque<Waiter*> joiners = std::move(g->joiners);
            g->joiners.clear();
            for (Waiter* w : joiners) wake(w);
        }
    }
}

void Scheduler::finish(Task* t) {
    try {
        (void)t->root.result();
    } catch (const Halt& halt) {
        first_error_ = std::make_exception_ptr(halt.diagnostic);
        clear_tasks();
        return;
    } catch (...) {
        begin_abort(std::current_exception());
        retire(t->id);
        return;
    }
    emit(t->id, "finish");
    retire(t->id);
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

// Report the earliest-blocked channel operation (joins only wait on others), else the earliest join.
void Scheduler::deadlock() {
    Task* pick = nullptr;
    for (auto& entry : tasks_) {
        Task* t = entry.second.get();
        if (t->state != Task::State::Blocked || !t->blocked) continue;
        if (!pick) {
            pick = t;
            continue;
        }
        bool chan = t->blocked->op != Op::Join, pchan = pick->blocked->op != Op::Join;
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
    }
    begin_abort(std::make_exception_ptr(d));
}

void Scheduler::clear_tasks() {
    aborting_ = true; // suppress wakes while tearing down
    ready_.clear();
    while (!tasks_.empty()) retire(std::prev(tasks_.end())->first);
}

void Scheduler::run(Routine<int> main, Position main_pos) {
    if (running_) throw std::logic_error("scheduler is already running");
    if (!main) throw std::logic_error("run requires a routine");
    running_ = true;
    aborting_ = false;
    first_error_ = nullptr;
    next_id_ = 0;
    seq_ = 0;
    main_pos_ = main_pos;
    ready_.push_back(add_task(std::move(main), nullptr)->id);

    while (!tasks_.empty()) {
        if (ready_.empty()) {
            if (aborting_) break; // nothing can block while aborting; defensive
            deadlock();
            continue;
        }
        const TaskId id = ready_.front();
        ready_.pop_front();
        auto it = tasks_.find(id);
        if (it == tasks_.end()) continue;
        Task* t = it->second.get();
        if (t->state != Task::State::Ready || !t->resume) continue;
        t->state = Task::State::Running;
        t->started = true;
        current_ = t;
        std::exchange(t->resume, {}).resume();
        current_ = nullptr;
        if (t->root.done()) {
            finish(t);
        } else if (t->state == Task::State::Running) {
            retire(id);
            begin_abort(std::make_exception_ptr(
                std::logic_error("task suspended outside the scheduler")));
        }
    }
    clear_tasks();
    running_ = false;
    if (first_error_) std::rethrow_exception(first_error_);
}

} // namespace salus::coop
