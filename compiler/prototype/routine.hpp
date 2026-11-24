#pragma once

#include <coroutine>
#include <exception>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace salus::coop {

namespace detail {
// 활성 Routine::sync() 호출의 깊이다. 스케줄러 연산은 그 안에서 실행되기를 거부한다.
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

// 중첩된 sync() 호출은 반환될 때까지 자신만의 다음 핸들을 가진다.
inline thread_local std::coroutine_handle<>* active_slot = nullptr;

// 깊은 Salus 호출이 제한된 네이티브 스택 공간을 쓰도록 재개 사이마다 드라이버로 돌아간다.
inline std::coroutine_handle<> transfer_to(std::coroutine_handle<> next) noexcept {
    if (active_slot) {
        *active_slot = next;
        return std::noop_coroutine();
    }
    return next;
}

// 다음에 재개할 코루틴을 반복해서 넘긴다. 재개가 연쇄적으로 이어질 때 C++ 호출 스택이 그 깊이만큼 자라는 일을 피한다.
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

// 자신의 프레임을 소유하는 지연·이동 전용 코루틴이다. void 대신 Routine<int>(co_return 0;)를 쓴다.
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
    // 스케줄러가 태스크의 루트를 시작/재개하는 데 쓰는 핸들이다. 소유권은 여기에 남는다.
    std::coroutine_handle<> handle() const noexcept { return h_; }

    // 완료된 루틴의 결과를 추출한다(그 예외를 다시 던진다).
    T result() {
        if (!done()) throw std::logic_error("routine result requested before completion");
        auto& p = h_.promise();
        if (p.error) std::rethrow_exception(p.error);
        return std::move(*p.value);
    }

    // 동기적임이 증명된 계산을 현재 스택에서 완료될 때까지 실행한다.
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
