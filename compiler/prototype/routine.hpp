#pragma once

#include <coroutine>
#include <exception>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace salus::coop {

namespace detail {
// Depth of active Routine::sync() calls; scheduler operations refuse to run inside one.
inline int& sync_depth() noexcept {
    static thread_local int depth = 0;
    return depth;
}

struct SyncRegion {
    SyncRegion() { ++sync_depth(); }
    ~SyncRegion() { --sync_depth(); }
    SyncRegion(const SyncRegion&) = delete;
    SyncRegion& operator=(const SyncRegion&) = delete;
};

// Nested sync() calls have their own next handle until they return.
inline thread_local std::coroutine_handle<>* active_slot = nullptr;

// Return to the driver between resumes so deep Salus calls use bounded native stack space.
inline std::coroutine_handle<> transfer_to(std::coroutine_handle<> next) noexcept {
    if (active_slot) {
        *active_slot = next;
        return std::noop_coroutine();
    }
    return next;
}

inline void resume_chain(std::coroutine_handle<> next) {
    struct Registration {
        std::coroutine_handle<>* saved;
        ~Registration() { active_slot = saved; }
    } registration{std::exchange(active_slot, &next)};
    while (next) std::exchange(next, {}).resume();
}
} // namespace detail

template <class T> class Routine;

namespace detail {
template <class T>
struct Promise {
    std::optional<T> value;
    std::exception_ptr error;
    std::coroutine_handle<> continuation = std::noop_coroutine();

    Routine<T> get_return_object() noexcept;
    std::suspend_always initial_suspend() noexcept { return {}; }
    struct Final {
        bool await_ready() noexcept { return false; }
        template <class P>
        std::coroutine_handle<> await_suspend(std::coroutine_handle<P> h) noexcept {
            return transfer_to(h.promise().continuation);
        }
        void await_resume() noexcept {}
    };
    Final final_suspend() noexcept { return {}; }
    template <class U> void return_value(U&& v) { value.emplace(std::forward<U>(v)); }
    void unhandled_exception() noexcept { error = std::current_exception(); }
};
} // namespace detail

// Lazy, move-only coroutine owning its frame. Use Routine<int> (co_return 0;) instead of void.
template <class T>
class [[nodiscard]] Routine {
    static_assert(!std::is_void_v<T>, "use Routine<int> instead of void");

public:
    using promise_type = detail::Promise<T>;
    using handle_type = std::coroutine_handle<promise_type>;

    Routine() noexcept = default;
    explicit Routine(handle_type h) noexcept : h_(h) {}
    Routine(Routine&& o) noexcept : h_(std::exchange(o.h_, {})) {}
    Routine& operator=(Routine&& o) noexcept {
        if (this != &o) {
            reset();
            h_ = std::exchange(o.h_, {});
        }
        return *this;
    }
    Routine(const Routine&) = delete;
    Routine& operator=(const Routine&) = delete;
    ~Routine() { reset(); }

    void reset() noexcept {
        if (h_) std::exchange(h_, {}).destroy();
    }
    explicit operator bool() const noexcept { return static_cast<bool>(h_); }
    bool done() const noexcept { return h_ && h_.done(); }
    // Handle used by the scheduler to start/resume the root of a task; ownership stays here.
    std::coroutine_handle<> handle() const noexcept { return h_; }

    // Extract the result of a completed routine (rethrows its exception).
    T result() {
        if (!done()) throw std::logic_error("routine result requested before completion");
        auto& p = h_.promise();
        if (p.error) std::rethrow_exception(p.error);
        return std::move(*p.value);
    }

    // Run a computation proven synchronous to completion on the current stack.
    T sync() {
        if (!h_) throw std::logic_error("sync on empty routine");
        if (!h_.done()) {
            detail::SyncRegion depth;
            detail::resume_chain(h_);
        }
        if (!h_.done()) {
            reset();
            throw std::logic_error("illegal suspension in synchronous routine");
        }
        return result();
    }

    struct Awaiter {
        handle_type h;
        bool await_ready() const noexcept { return !h || h.done(); }
        std::coroutine_handle<> await_suspend(std::coroutine_handle<> c) noexcept {
            h.promise().continuation = c;
            return detail::transfer_to(h);
        }
        T await_resume() {
            if (!h) throw std::logic_error("await on empty routine");
            auto& p = h.promise();
            if (p.error) std::rethrow_exception(p.error);
            return std::move(*p.value);
        }
    };
    Awaiter operator co_await() && noexcept { return {h_}; }

private:
    handle_type h_{};
};

template <class T>
Routine<T> detail::Promise<T>::get_return_object() noexcept {
    return Routine<T>(std::coroutine_handle<Promise>::from_promise(*this));
}

} // namespace salus::coop
