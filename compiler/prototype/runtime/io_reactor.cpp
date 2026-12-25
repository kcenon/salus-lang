#include "io_reactor.hpp"

#include <algorithm>
#include <cerrno>
#include <limits>
#include <utility>

#ifndef _WIN32
#include <poll.h>
#include <unistd.h>
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__) || defined(__DragonFly__)
#define SALUS_REACTOR_KQUEUE 1
#include <fcntl.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/types.h>
#elif defined(__linux__)
#define SALUS_REACTOR_EPOLL 1
#include <sys/epoll.h>
#endif
#endif

namespace salus::coop {
namespace {

constexpr std::int32_t kIoReady = 0;
constexpr std::int32_t kIoError = -1;
constexpr std::int32_t kIoTimeout = -2;

#ifndef _WIN32
std::int32_t wait_fd_poll(int fd, IoInterest interest, IoReactor::TimePoint deadline) noexcept {
    const short events = interest == IoInterest::Write ? POLLOUT : POLLIN;
    for (;;) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - IoReactor::Clock::now()).count();
        if (left <= 0) return kIoTimeout;
        const int timeout_ms = static_cast<int>(std::min<long long>(left, std::numeric_limits<int>::max()));
        pollfd descriptor{fd, events, 0};
        const int ready = ::poll(&descriptor, 1, timeout_ms);
        if (ready > 0) return (descriptor.revents & POLLNVAL) ? kIoError : kIoReady;
        if (ready == 0) return kIoTimeout;
        if (errno != EINTR) return kIoError;
    }
}

#if defined(SALUS_REACTOR_KQUEUE) || defined(SALUS_REACTOR_EPOLL)
struct ThreadWaitBackend {
    int fd = -1;
    pid_t pid = 0;

    ~ThreadWaitBackend() { reset(); }

    void reset() noexcept {
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
        pid = 0;
    }

    int acquire() noexcept {
        const pid_t cur = ::getpid();
        if (fd >= 0 && pid == cur) return fd;
        reset();
#if defined(SALUS_REACTOR_KQUEUE)
        const int next = ::kqueue();
        if (next >= 0) (void)::fcntl(next, F_SETFD, FD_CLOEXEC);
#elif defined(SALUS_REACTOR_EPOLL)
        const int next = ::epoll_create1(EPOLL_CLOEXEC);
#endif
        if (next >= 0) {
            fd = next;
            pid = cur;
        }
        return fd;
    }
};

ThreadWaitBackend& tls_wait_backend() noexcept {
    thread_local ThreadWaitBackend backend{};
    return backend;
}
#endif

#if defined(SALUS_REACTOR_KQUEUE)
std::int16_t kqueue_filter(IoInterest interest) noexcept {
    return interest == IoInterest::Write ? EVFILT_WRITE : EVFILT_READ;
}

std::int32_t wait_fd_kqueue(int fd, IoInterest interest, IoReactor::TimePoint deadline) noexcept {
    const int kq = tls_wait_backend().acquire();
    if (kq < 0) {
        if (errno == EMFILE || errno == ENFILE) return wait_fd_poll(fd, interest, deadline);
        return kIoError;
    }

    struct kevent change{};
    EV_SET(&change, static_cast<uintptr_t>(fd), kqueue_filter(interest), EV_ADD | EV_ONESHOT, 0, 0, nullptr);
    bool registered = false;
    auto cleanup_kqueue = [&]() noexcept {
        if (!registered) return;
        struct kevent del{};
        EV_SET(&del, static_cast<uintptr_t>(fd), kqueue_filter(interest), EV_DELETE, 0, 0, nullptr);
        (void)::kevent(kq, &del, 1, nullptr, 0, nullptr);
    };
    for (;;) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - IoReactor::Clock::now()).count();
        if (left <= 0) {
            cleanup_kqueue();
            return kIoTimeout;
        }
        struct timespec ts{};
        ts.tv_sec = static_cast<time_t>(left / 1000);
        ts.tv_nsec = static_cast<long>((left % 1000) * 1000000LL);
        struct kevent out{};
        const int ready = ::kevent(kq, registered ? nullptr : &change, registered ? 0 : 1, &out, 1, &ts);
        registered = true;
        if (ready > 0) {
            if ((out.flags & EV_ERROR) != 0) {
                if (out.data == EINTR) {
                    registered = false;
                    continue;
                }
                return kIoError;
            }
            return kIoReady;
        }
        if (ready == 0) {
            cleanup_kqueue();
            return kIoTimeout;
        }
        if (errno != EINTR) {
            cleanup_kqueue();
            return kIoError;
        }
        registered = false;
    }
}
#elif defined(SALUS_REACTOR_EPOLL)
std::uint32_t epoll_mask(IoInterest interest) noexcept {
    return interest == IoInterest::Write ? EPOLLOUT : (EPOLLIN | EPOLLRDHUP);
}

std::int32_t wait_fd_epoll(int fd, IoInterest interest, IoReactor::TimePoint deadline) noexcept {
    const int ep = tls_wait_backend().acquire();
    if (ep < 0) {
        if (errno == EMFILE || errno == ENFILE || errno == ENOSYS) return wait_fd_poll(fd, interest, deadline);
        return kIoError;
    }

    epoll_event ev{};
    ev.events = epoll_mask(interest);
    ev.data.fd = fd;
    if (::epoll_ctl(ep, EPOLL_CTL_ADD, fd, &ev) < 0) {
        if (errno == EPERM || errno == EEXIST) return wait_fd_poll(fd, interest, deadline);
        return kIoError;
    }
    struct EpDelGuard {
        int ep;
        int fd;
        ~EpDelGuard() { (void)::epoll_ctl(ep, EPOLL_CTL_DEL, fd, nullptr); }
    } del_guard{ep, fd};

    for (;;) {
        const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline - IoReactor::Clock::now()).count();
        if (left <= 0) return kIoTimeout;
        const int timeout_ms = static_cast<int>(std::min<long long>(left, std::numeric_limits<int>::max()));
        epoll_event out{};
        const int ready = ::epoll_wait(ep, &out, 1, timeout_ms);
        if (ready > 0) return kIoReady;
        if (ready == 0) return kIoTimeout;
        if (errno != EINTR) return kIoError;
    }
}
#endif
#endif // _WIN32

} // namespace

IoReactor::~IoReactor() {
    close_backend();
}

const char* IoReactor::backend_name() noexcept {
#if defined(SALUS_REACTOR_KQUEUE)
    return "kqueue";
#elif defined(SALUS_REACTOR_EPOLL)
    return "epoll";
#else
    return "poll";
#endif
}

std::int32_t IoReactor::wait_fd(int fd, IoInterest interest, TimePoint deadline) noexcept {
#ifdef _WIN32
    (void)fd;
    (void)interest;
    (void)deadline;
    return kIoError;
#elif defined(SALUS_REACTOR_KQUEUE)
    return wait_fd_kqueue(fd, interest, deadline);
#elif defined(SALUS_REACTOR_EPOLL)
    return wait_fd_epoll(fd, interest, deadline);
#else
    return wait_fd_poll(fd, interest, deadline);
#endif
}

void IoReactor::ensure_backend() noexcept {
    if (backend_fd_ >= 0 || poll_fallback_) return;
#ifdef _WIN32
    poll_fallback_ = true;
#elif defined(SALUS_REACTOR_KQUEUE)
    const int kq = ::kqueue();
    if (kq < 0) {
        poll_fallback_ = true;
        return;
    }
    (void)::fcntl(kq, F_SETFD, FD_CLOEXEC);
    backend_fd_ = kq;
#elif defined(SALUS_REACTOR_EPOLL)
    const int ep = ::epoll_create1(EPOLL_CLOEXEC);
    if (ep < 0) {
        poll_fallback_ = true;
        return;
    }
    backend_fd_ = ep;
#else
    poll_fallback_ = true;
#endif
}

void IoReactor::close_backend() noexcept {
#ifndef _WIN32
    if (backend_fd_ >= 0) {
        ::close(backend_fd_);
        backend_fd_ = -1;
    }
#endif
    poll_fallback_ = false;
}

void IoReactor::add_to_backend(WaitEntry& entry) noexcept {
#ifndef _WIN32
    if (poll_fallback_ || backend_fd_ < 0 || entry.fd < 0) return;
#if defined(SALUS_REACTOR_KQUEUE)
    struct kevent kev{};
    EV_SET(&kev, static_cast<uintptr_t>(entry.fd), kqueue_filter(entry.interest),
           EV_ADD | EV_ONESHOT, 0, 0, nullptr);
    if (::kevent(backend_fd_, &kev, 1, nullptr, 0, nullptr) == 0) {
        entry.in_kernel = true;
    }
#elif defined(SALUS_REACTOR_EPOLL)
    sync_fd_backend(entry.fd, false);
    entry.in_kernel = !poll_fallback_;
#else
    (void)entry;
#endif
#else
    (void)entry;
#endif
}

void IoReactor::sync_fd_backend(int fd, bool removed_entry) noexcept {
#if !defined(_WIN32)
    if (poll_fallback_ || backend_fd_ < 0 || fd < 0) return;
#if defined(SALUS_REACTOR_KQUEUE)
    for (const IoInterest interest : {IoInterest::Read, IoInterest::Write}) {
        const bool still_needed = std::any_of(entries_.begin(), entries_.end(), [&](const WaitEntry& e) {
            return e.fd == fd && e.interest == interest;
        });
        if (!still_needed && removed_entry) {
            struct kevent kev{};
            EV_SET(&kev, static_cast<uintptr_t>(fd), kqueue_filter(interest), EV_DELETE, 0, 0, nullptr);
            (void)::kevent(backend_fd_, &kev, 1, nullptr, 0, nullptr);
        }
    }
#elif defined(SALUS_REACTOR_EPOLL)
    (void)removed_entry;
    std::uint32_t mask = 0;
    for (const WaitEntry& e : entries_) {
        if (e.fd == fd) mask |= epoll_mask(e.interest);
    }
    if (mask == 0) {
        (void)::epoll_ctl(backend_fd_, EPOLL_CTL_DEL, fd, nullptr);
        return;
    }
    epoll_event ev{};
    ev.events = mask | EPOLLONESHOT;
    ev.data.fd = fd;
    if (::epoll_ctl(backend_fd_, EPOLL_CTL_MOD, fd, &ev) < 0) {
        if (errno == ENOENT) {
            if (::epoll_ctl(backend_fd_, EPOLL_CTL_ADD, fd, &ev) < 0 && errno == EPERM) {
                poll_fallback_ = true;
            }
        } else if (errno == EPERM) {
            poll_fallback_ = true;
        }
    }
#else
    (void)removed_entry;
#endif
#else
    (void)fd;
    (void)removed_entry;
#endif
}

std::uint64_t IoReactor::register_wait(int fd, IoInterest interest, TimePoint deadline, ReadyFn on_ready) {
    ensure_backend();
    const std::uint64_t token = next_token_++;
    WaitEntry entry{token, fd, interest, deadline, std::move(on_ready), false};
    entries_.push_back(std::move(entry));
    add_to_backend(entries_.back());
    return token;
}

void IoReactor::cancel_wait(std::uint64_t token) {
    auto it = std::find_if(entries_.begin(), entries_.end(), [&](const WaitEntry& e) {
        return e.token == token;
    });
    if (it == entries_.end()) return;
    const int fd = it->fd;
    entries_.erase(it);
    sync_fd_backend(fd, true);
}

void IoReactor::deregister_fd(int fd) {
    bool removed = false;
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->fd == fd) {
            it = entries_.erase(it);
            removed = true;
        } else {
            ++it;
        }
    }
    if (removed) sync_fd_backend(fd, true);
}

std::size_t IoReactor::poll_once(std::int32_t max_wait_ms) {
    std::vector<std::pair<ReadyFn, std::int32_t>> callbacks;
    const auto now = Clock::now();
    std::vector<int> touched_fds;

    for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->fd < 0) {
            callbacks.emplace_back(std::move(it->on_ready), kIoError);
            it = entries_.erase(it);
        } else if (it->deadline <= now) {
            touched_fds.push_back(it->fd);
            callbacks.emplace_back(std::move(it->on_ready), kIoTimeout);
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
    for (int fd : touched_fds) sync_fd_backend(fd, true);

    if (!entries_.empty() && callbacks.empty()) {
        std::int64_t wait_ms = std::max<std::int32_t>(0, max_wait_ms);
        if (wait_ms > 0) {
            for (const WaitEntry& e : entries_) {
                const auto rem = std::chrono::ceil<std::chrono::milliseconds>(e.deadline - now).count();
                if (rem <= 0) {
                    wait_ms = 0;
                    break;
                }
                wait_ms = std::min<std::int64_t>(wait_ms, rem);
            }
        }
        wait_ms = std::clamp<std::int64_t>(wait_ms, 0, 60000);

#ifndef _WIN32
        auto dispatch_ready_fd = [&](int fd, IoInterest interest, std::int32_t status) {
            bool removed = false;
            for (auto it = entries_.begin(); it != entries_.end();) {
                if (it->fd == fd && (status == kIoError || it->interest == interest)) {
                    callbacks.emplace_back(std::move(it->on_ready), status);
                    it = entries_.erase(it);
                    removed = true;
                } else {
                    ++it;
                }
            }
            if (removed) sync_fd_backend(fd, false);
        };

#if defined(SALUS_REACTOR_KQUEUE)
        if (!poll_fallback_ && backend_fd_ >= 0) {
            struct kevent events[64]{};
            struct timespec ts{};
            ts.tv_sec = static_cast<time_t>(wait_ms / 1000);
            ts.tv_nsec = static_cast<long>((wait_ms % 1000) * 1000000LL);
            const int n = ::kevent(backend_fd_, nullptr, 0, events, 64, &ts);
            for (int i = 0; i < n; ++i) {
                const int fd = static_cast<int>(events[i].ident);
                const IoInterest interest = (events[i].filter == EVFILT_WRITE) ? IoInterest::Write : IoInterest::Read;
                const std::int32_t st = (events[i].flags & EV_ERROR) != 0 ? kIoError : kIoReady;
                dispatch_ready_fd(fd, interest, st);
            }
        }
#elif defined(SALUS_REACTOR_EPOLL)
        if (!poll_fallback_ && backend_fd_ >= 0) {
            epoll_event events[64]{};
            const int n = ::epoll_wait(backend_fd_, events, 64, static_cast<int>(wait_ms));
            for (int i = 0; i < n; ++i) {
                const int fd = events[i].data.fd;
                const std::uint32_t ev = events[i].events;
                if (ev & EPOLLERR) {
                    dispatch_ready_fd(fd, IoInterest::Read, kIoReady);
                    dispatch_ready_fd(fd, IoInterest::Write, kIoReady);
                } else {
                    if (ev & (EPOLLIN | EPOLLRDHUP | EPOLLHUP)) dispatch_ready_fd(fd, IoInterest::Read, kIoReady);
                    if (ev & (EPOLLOUT | EPOLLHUP)) dispatch_ready_fd(fd, IoInterest::Write, kIoReady);
                }
            }
        }
#endif
        if (poll_fallback_ || backend_fd_ < 0) {
            std::vector<pollfd> pfds;
            pfds.reserve(entries_.size());
            for (const WaitEntry& e : entries_) {
                const short ev = e.interest == IoInterest::Write ? POLLOUT : POLLIN;
                pfds.push_back(pollfd{e.fd, ev, 0});
            }
            if (!pfds.empty()) {
                const int n = ::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), static_cast<int>(wait_ms));
                if (n > 0) {
                    for (const pollfd& p : pfds) {
                        if (p.revents == 0) continue;
                        const IoInterest interest = (p.events & POLLOUT) ? IoInterest::Write : IoInterest::Read;
                        const std::int32_t st = (p.revents & POLLNVAL) ? kIoError : kIoReady;
                        dispatch_ready_fd(p.fd, interest, st);
                    }
                }
            }
        }
#endif // _WIN32

        const auto after = Clock::now();
        touched_fds.clear();
        for (auto it = entries_.begin(); it != entries_.end();) {
            if (it->deadline <= after) {
                touched_fds.push_back(it->fd);
                callbacks.emplace_back(std::move(it->on_ready), kIoTimeout);
                it = entries_.erase(it);
            } else {
                ++it;
            }
        }
        for (int fd : touched_fds) sync_fd_backend(fd, true);
    }

    const std::size_t fired = callbacks.size();
    for (auto& [cb, st] : callbacks) {
        if (cb) cb(st);
    }
    return fired;
}

} // namespace salus::coop
