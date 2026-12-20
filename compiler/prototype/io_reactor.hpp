#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace salus::coop {

enum class IoInterest : std::uint8_t {
    Read = 1,
    Write = 2,
};

// Cross-platform OS async I/O readiness multiplexer:
// - macOS/BSD: kqueue (lazy initialization, EMFILE-safe poll fallback)
// - Linux: epoll (lazy initialization, EMFILE/EPERM-safe poll fallback)
// - Generic POSIX fallback: poll
class IoReactor {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;
    using ReadyFn = std::function<void(std::int32_t status)>;

    IoReactor() noexcept = default;
    ~IoReactor();
    IoReactor(const IoReactor&) = delete;
    IoReactor& operator=(const IoReactor&) = delete;

    static const char* backend_name() noexcept;

    // Synchronous single-fd OS wait backed by kqueue/epoll (with EMFILE/EPERM poll fallback).
    // Returns 0 when ready (including EOF/HUP), -2 on timeout, -1 on error.
    static std::int32_t wait_fd(int fd, IoInterest interest, TimePoint deadline) noexcept;

    std::uint64_t register_wait(int fd, IoInterest interest, TimePoint deadline, ReadyFn on_ready);
    void cancel_wait(std::uint64_t token);
    void deregister_fd(int fd);
    bool has_pending() const noexcept { return !entries_.empty(); }
    std::size_t pending_count() const noexcept { return entries_.size(); }
    std::size_t poll_once(std::int32_t max_wait_ms);

private:
    struct WaitEntry {
        std::uint64_t token = 0;
        int fd = -1;
        IoInterest interest = IoInterest::Read;
        TimePoint deadline{};
        ReadyFn on_ready;
        bool in_kernel = false;
    };

    void ensure_backend() noexcept;
    void close_backend() noexcept;
    void add_to_backend(WaitEntry& entry) noexcept;
    void sync_fd_backend(int fd, bool removed_entry) noexcept;

    int backend_fd_ = -1;
    bool poll_fallback_ = false;
    std::uint64_t next_token_ = 1;
    std::vector<WaitEntry> entries_;
};

} // namespace salus::coop
