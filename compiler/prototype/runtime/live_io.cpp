#include "live_io.hpp"
#include "io_reactor.hpp"
#include "scalar_io.hpp"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <dirent.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace salus::live_io {
namespace {

constexpr std::int32_t max_buffer = 16 * 1024 * 1024;
constexpr std::int32_t max_total_buffer = 64 * 1024 * 1024;
constexpr std::int32_t max_buffers = 128;
std::atomic<std::int32_t> allocated_bytes{0};
std::atomic<std::int32_t> allocated_buffers{0};

class Reservation {
public:
    Reservation(std::atomic<std::int32_t>& amount, std::int32_t requested, std::int32_t limit)
        : amount_(amount), reserved_(requested) {
        auto previous = amount_.load();
        do {
            if (requested > limit - previous) throw Error("binary buffer budget exceeded");
        } while (!amount_.compare_exchange_weak(previous, previous + requested));
    }
    ~Reservation() { amount_.fetch_sub(reserved_); }
    Reservation(const Reservation&) = delete;
    Reservation& operator=(const Reservation&) = delete;
private:
    std::atomic<std::int32_t>& amount_;
    std::int32_t reserved_;
};

struct Buffer : Resource {
    Buffer(std::int32_t capacity, std::string_view initial)
        : Resource(Kind::Bytes), capacity(capacity), count(allocated_buffers, 1, max_buffers),
          budget(allocated_bytes, capacity, max_total_buffer) {
        data.reserve(static_cast<std::size_t>(capacity));
        data.insert(data.end(), initial.begin(), initial.end());
    }
    const std::int32_t capacity;
    Reservation count, budget;
    std::vector<std::uint8_t> data;

    std::int32_t remaining() const { return capacity - static_cast<std::int32_t>(data.size()); }
};

template<class T>
T& resource(Resource* ptr, Kind expected) {
    if (!ptr || ptr->kind != expected) throw Error("invalid binary I/O resource");
    return static_cast<T&>(*ptr);
}

#ifndef _WIN32
constexpr std::int32_t io_error = -1;
constexpr std::int32_t io_timeout = -2;
constexpr std::int32_t no_capacity = -3;

class Fd {
public:
    explicit Fd(int value) : value_(value) {}
    ~Fd() { if (value_ >= 0) ::close(value_); }
    Fd(Fd&& other) noexcept : value_(std::exchange(other.value_, -1)) {}
    Fd& operator=(Fd&& other) noexcept {
        if (this != &other) {
            if (value_ >= 0) ::close(value_);
            value_ = std::exchange(other.value_, -1);
        }
        return *this;
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return value_; }
    int release() noexcept { return std::exchange(value_, -1); }
    bool close() { return ::close(std::exchange(value_, -1)) == 0; }
private:
    int value_;
};

struct Socket : Resource {
    Socket(Kind kind, Fd descriptor, std::int32_t port = 0)
        : Resource(kind), descriptor(std::move(descriptor)), port(port) {}
    Fd descriptor;
    std::int32_t port;
    bool failed = false;
    std::int32_t connect_status = 0;
};

using Clock = std::chrono::steady_clock;
using Deadline = Clock::time_point;

Deadline deadline(std::int32_t milliseconds) {
    if (milliseconds < 1 || milliseconds > 60000) throw Error("TCP timeout must be in 1..60000 ms");
    return Clock::now() + std::chrono::milliseconds(milliseconds);
}

std::int32_t wait_for(int fd, short events, Deadline at) {
    const auto interest = (events & POLLOUT) ? salus::coop::IoInterest::Write : salus::coop::IoInterest::Read;
    return salus::coop::IoReactor::wait_fd(fd, interest, at);
}

std::unique_ptr<Resource> make_failed_socket(std::int32_t status) {
    // 실패 값도 같은 소유권 규칙을 따르며 열린 디스크립터를 갖지 않는다.
    auto stream = std::make_unique<Socket>(Kind::Stream, Fd(-1));
    stream->failed = true;
    stream->connect_status = status;
    return stream;
}

std::int32_t check_so_error(int fd) noexcept {
    int status = 0;
    socklen_t length = sizeof(status);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &status, &length) < 0) return io_error;
    if (status == ETIMEDOUT) return io_timeout;
    return status != 0 ? io_error : 0;
}

bool retryable(int error) { return error == EINTR || error == EAGAIN || error == EWOULDBLOCK; }

Fd configure(Fd fd) {
    if (fd.get() < 0) throw Error("cannot create a loopback TCP socket");
    if (::fcntl(fd.get(), F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(fd.get(), F_SETFL, O_NONBLOCK) < 0)
        throw Error("cannot configure the loopback TCP socket");
#ifdef SIGPIPE
    static const bool sigpipe_ignored = []() {
        std::signal(SIGPIPE, SIG_IGN);
        return true;
    }();
    (void)sigpipe_ignored;
#endif
#ifdef SO_NOSIGPIPE
    const int enabled = 1;
    if (::setsockopt(fd.get(), SOL_SOCKET, SO_NOSIGPIPE, &enabled, sizeof(enabled)) < 0)
        throw Error("cannot configure the loopback TCP socket");
#endif
    return fd;
}

sockaddr_in loopback(std::int32_t port) {
    if (port < 0 || port > 65535) throw Error("TCP port must be in 0..65535");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(static_cast<std::uint16_t>(port));
    return address;
}

std::unique_ptr<Resource> listen(std::int32_t port) {
    auto address = loopback(port);
    auto fd = configure(Fd(::socket(AF_INET, SOCK_STREAM, 0)));
    if (::bind(fd.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0 ||
        ::listen(fd.get(), 8) < 0) throw Error("cannot listen on loopback TCP");
    socklen_t length = sizeof(address);
    if (::getsockname(fd.get(), reinterpret_cast<sockaddr*>(&address), &length) < 0)
        throw Error("cannot get the loopback TCP port");
    return std::make_unique<Socket>(Kind::Listener, std::move(fd), ntohs(address.sin_port));
}

std::unique_ptr<Resource> accept(Socket& listener, std::int32_t timeout) {
    const auto end = deadline(timeout);
    for (;;) {
        const auto ready = wait_for(listener.descriptor.get(), POLLIN, end);
        if (ready != 0) throw Error(ready == io_timeout ? "loopback TCP accept timed out" : "loopback TCP accept failed");
        const int fd = ::accept(listener.descriptor.get(), nullptr, nullptr);
        if (fd >= 0) return std::make_unique<Socket>(Kind::Stream, configure(Fd(fd)));
        if (!retryable(errno) && errno != ECONNABORTED
#ifdef EPROTO
            && errno != EPROTO
#endif
        ) throw Error("loopback TCP accept failed");
    }
}

struct ConnectTimeout : Error {
    using Error::Error;
};

std::unique_ptr<Socket> connect_socket(const sockaddr_in& address, Deadline end) {
    auto fd = configure(Fd(::socket(AF_INET, SOCK_STREAM, 0)));
    if (::connect(fd.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) < 0) {
        if (errno == ETIMEDOUT) throw ConnectTimeout("loopback TCP connect failed");
        if (errno != EINPROGRESS && errno != EINTR) throw Error("loopback TCP connect failed");
        const auto ready = wait_for(fd.get(), POLLOUT, end);
        if (ready == io_timeout) throw ConnectTimeout("loopback TCP connect timed out");
        if (ready != 0) throw Error("loopback TCP connect failed");
        int status = 0;
        socklen_t length = sizeof(status);
        if (::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &status, &length) < 0)
            throw Error("loopback TCP connect failed");
        if (status == ETIMEDOUT) throw ConnectTimeout("loopback TCP connect failed");
        if (status != 0) throw Error("loopback TCP connect failed");
    }
    return std::make_unique<Socket>(Kind::Stream, std::move(fd));
}

std::unique_ptr<Resource> connect(std::int32_t port, std::int32_t timeout, bool recover) {
    if (port == 0) throw Error("TCP connect requires a nonzero port");
    const auto address = loopback(port);
    const auto end = deadline(timeout);
    std::int32_t status;
    try {
        return connect_socket(address, end);
    } catch (const ConnectTimeout&) {
        if (!recover) throw;
        status = io_timeout;
    } catch (const Error&) {
        if (!recover) throw;
        status = io_error;
    }
    // 실패 값도 같은 소유권 규칙을 따르며 열린 디스크립터를 갖지 않는다.
    auto stream = std::make_unique<Socket>(Kind::Stream, Fd(-1));
    stream->failed = true;
    stream->connect_status = status;
    return stream;
}

std::unique_ptr<Resource> listen_addr(std::string_view host, std::int32_t port) {
    if (port < 0 || port > 65535) throw Error("TCP port must be in 0..65535");
    if (host.empty() || host.size() > 255 || host.find('\0') != std::string_view::npos)
        throw Error("TCP bind host is invalid");
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    addrinfo* result = nullptr;
    const std::string host_str(host);
    const std::string port_str = std::to_string(port);
    if (::getaddrinfo(host_str.c_str(), port_str.c_str(), &hints, &result) != 0 || !result)
        throw Error("cannot resolve TCP bind address");
    struct AddrGuard {
        addrinfo* ptr;
        ~AddrGuard() { if (ptr) ::freeaddrinfo(ptr); }
    } guard{result};
    for (addrinfo* ai = result; ai != nullptr; ai = ai->ai_next) {
        int raw = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (raw < 0) continue;
        Fd fd = configure(Fd(raw));
        const int reuse = 1;
        (void)::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        if (::bind(fd.get(), ai->ai_addr, ai->ai_addrlen) < 0 || ::listen(fd.get(), 64) < 0) continue;
        sockaddr_storage bound{};
        socklen_t bound_len = sizeof(bound);
        if (::getsockname(fd.get(), reinterpret_cast<sockaddr*>(&bound), &bound_len) < 0)
            throw Error("cannot get bound TCP port");
        std::int32_t actual_port = 0;
        if (bound.ss_family == AF_INET)
            actual_port = ntohs(reinterpret_cast<const sockaddr_in*>(&bound)->sin_port);
        else if (bound.ss_family == AF_INET6)
            actual_port = ntohs(reinterpret_cast<const sockaddr_in6*>(&bound)->sin6_port);
        return std::make_unique<Socket>(Kind::Listener, std::move(fd), actual_port);
    }
    throw Error("cannot bind or listen on TCP address");
}

std::int32_t resolve_tcp_addr_bounded(const std::string& host_str, const std::string& port_str,
                                      std::chrono::steady_clock::time_point end, addrinfo** out_res);

std::unique_ptr<Resource> connect_addr(std::string_view host, std::int32_t port, std::int32_t timeout, bool recover) {
    if (port <= 0 || port > 65535) throw Error("TCP connect requires a port in 1..65535");
    if (host.empty() || host.size() > 255 || host.find('\0') != std::string_view::npos)
        throw Error("TCP connect host is invalid");
    const auto end = deadline(timeout);
    addrinfo* result = nullptr;
    const std::string host_str(host);
    const std::string port_str = std::to_string(port);
    const std::int32_t dns_status = resolve_tcp_addr_bounded(host_str, port_str, end, &result);
    if (dns_status != 0 || !result) {
        if (!recover) {
            throw Error(dns_status == io_timeout ? "TCP connect timed out" : "cannot resolve TCP host");
        }
        auto stream = std::make_unique<Socket>(Kind::Stream, Fd(-1));
        stream->failed = true;
        stream->connect_status = (dns_status == io_timeout) ? io_timeout : io_error;
        return stream;
    }
    struct AddrGuard {
        addrinfo* ptr;
        ~AddrGuard() { if (ptr) ::freeaddrinfo(ptr); }
    } guard{result};
    std::int32_t last_status = io_error;
    for (addrinfo* ai = result; ai != nullptr; ai = ai->ai_next) {
        int raw = ::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (raw < 0) continue;
        Fd fd = configure(Fd(raw));
        if (::connect(fd.get(), ai->ai_addr, ai->ai_addrlen) < 0) {
            if (errno == ETIMEDOUT) { last_status = io_timeout; continue; }
            if (errno != EINPROGRESS && errno != EINTR) { last_status = io_error; continue; }
            const auto ready = wait_for(fd.get(), POLLOUT, end);
            if (ready == io_timeout) { last_status = io_timeout; break; }
            if (ready != 0) { last_status = io_error; continue; }
            int so_err = 0;
            socklen_t len = sizeof(so_err);
            if (::getsockopt(fd.get(), SOL_SOCKET, SO_ERROR, &so_err, &len) < 0 || so_err != 0) {
                last_status = (so_err == ETIMEDOUT) ? io_timeout : io_error;
                continue;
            }
        }
        return std::make_unique<Socket>(Kind::Stream, std::move(fd));
    }
    if (!recover) throw Error(last_status == io_timeout ? "TCP connect timed out" : "TCP connect failed");
    auto stream = std::make_unique<Socket>(Kind::Stream, Fd(-1));
    stream->failed = true;
    stream->connect_status = last_status;
    return stream;
}

// 한 번의 성공한 recv만 뒤에 붙인다. EOF나 기한 초과에서 임시로 늘린 영역을 버려
// 앞선 읽기의 바이트와 부분 프레임이 호출자 버퍼에 그대로 남게 한다.
std::int32_t read(Socket& stream, Buffer& buffer, std::int32_t count, std::int32_t timeout) {
    const auto end = deadline(timeout);
    if (count <= 0) throw Error("TCP read count must be positive");
    if (count > buffer.remaining()) return no_capacity;
    if (stream.failed) return io_error;
    const auto before = buffer.data.size();
    buffer.data.resize(before + static_cast<std::size_t>(count));
    auto result = io_error;
    for (;;) {
        result = wait_for(stream.descriptor.get(), POLLIN, end);
        if (result != 0) break;
        const auto got = ::recv(stream.descriptor.get(), buffer.data.data() + before, count, 0);
        if (got >= 0) {
            result = static_cast<std::int32_t>(got);
            break;
        }
        if (!retryable(errno)) {
            result = io_error;
            break;
        }
    }
    buffer.data.resize(before + (result > 0 ? static_cast<std::size_t>(result) : 0u));
    return result;
}

// 부분 전송 뒤 실패하면 상대가 이미 받은 접두부를 취소할 수 없다. 스트림을 실패로
// 표시해 다음 호출이 같은 메시지를 처음부터 보내며 바이트 흐름을 손상하지 않게 한다.
std::int32_t write(Socket& stream, const Buffer& buffer, std::int32_t timeout) {
    const auto end = deadline(timeout);
    if (stream.failed) return io_error;
    std::size_t sent = 0;
    while (sent < buffer.data.size()) {
        const auto ready = wait_for(stream.descriptor.get(), POLLOUT, end);
        if (ready != 0) {
            if (sent > 0 || ready == io_error) stream.failed = true;
            return ready;
        }
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        const auto count = ::send(stream.descriptor.get(), buffer.data.data() + sent, buffer.data.size() - sent, flags);
        if (count > 0) sent += static_cast<std::size_t>(count);
        else if (count == 0 || !retryable(errno)) {
            stream.failed = true;
            return io_error;
        }
    }
    return static_cast<std::int32_t>(sent);
}
// 호출자가 호스트 경로를 지정한다. 파일 이름에 해당하는 심볼릭 링크는 따라가지 않는다.
bool valid_file_path(std::string_view path) {
    return !path.empty() && path.size() <= 4096 && path.find('\0') == std::string_view::npos;
}

std::int32_t read_file(std::string_view path, Buffer& output) {
    if (!valid_file_path(path)) return io_error;
    const Fd file(::open(std::string(path).c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    struct stat info{};
    if (file.get() < 0 || ::fstat(file.get(), &info) < 0 || !S_ISREG(info.st_mode)) return io_error;
    if (info.st_size > output.remaining()) return no_capacity;

    const auto before = output.data.size();
    const auto available = static_cast<std::size_t>(output.remaining());
    output.data.resize(before + available);
    std::size_t read = 0;
    while (read < available) {
        const auto count = ::read(file.get(), output.data.data() + before + read, available - read);
        if (count > 0) read += static_cast<std::size_t>(count);
        else if (count == 0) break;
        else if (errno != EINTR) {
            output.data.resize(before);
            return io_error;
        }
    }
    if (read == available) {
        std::uint8_t extra;
        ssize_t count;
        do count = ::read(file.get(), &extra, 1); while (count < 0 && errno == EINTR);
        if (count != 0) {
            output.data.resize(before);
            return count > 0 ? no_capacity : io_error;
        }
    }
    output.data.resize(before + read);
    return static_cast<std::int32_t>(read);
}

constexpr std::int32_t file_conflict = -4;

std::int32_t compare_existing(int directory, const std::string& name, const Buffer& expected) {
    const Fd current(::openat(directory, name.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    if (current.get() < 0) return errno == ELOOP ? file_conflict : io_error;
    struct stat info{};
    if (::fstat(current.get(), &info) < 0) return io_error;
    if (!S_ISREG(info.st_mode) || info.st_size != static_cast<off_t>(expected.data.size())) return file_conflict;

    std::array<std::uint8_t, 4096> chunk{};
    std::size_t checked = 0;
    for (;;) {
        const auto count = ::read(current.get(), chunk.data(), chunk.size());
        if (count == 0) return checked == expected.data.size() ? 1 : file_conflict;
        if (count < 0) {
            if (errno == EINTR) continue;
            return io_error;
        }
        const auto size = static_cast<std::size_t>(count);
        if (size > expected.data.size() - checked ||
            !std::equal(chunk.begin(), chunk.begin() + size, expected.data.begin() + checked)) return file_conflict;
        checked += size;
    }
}

// 임시 파일의 내용을 동기화한 뒤 같은 디렉터리에 덮어쓰기 없이 게시한다. 목적지가
// 이미 있으면 동일 바이트의 재전송과 이름 충돌을 구분하고 성공 전에 디렉터리도 동기화한다.
std::int32_t publish_file(std::string_view path, const Buffer& bytes) {
    if (!valid_file_path(path)) return io_error;
    const auto slash = path.rfind('/');
    const auto directory_name = slash == std::string_view::npos ? "." :
        slash == 0 ? "/" : std::string(path.substr(0, slash));
    const auto name = std::string(path.substr(slash == std::string_view::npos ? 0 : slash + 1));
    if (name.empty() || name == "." || name == "..") return io_error;
    const Fd directory(::open(directory_name.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC));
    if (directory.get() < 0) return io_error;

    static std::atomic<std::uint64_t> sequence{0};
    for (int tries = 0; tries < 64; ++tries) {
        const auto temporary = ".salus-store-" + std::to_string(::getpid()) + "-" +
                               std::to_string(sequence.fetch_add(1));
        if (temporary == name) continue;
        Fd file(::openat(directory.get(), temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
        if (file.get() < 0) {
            if (errno == EEXIST) continue;
            return io_error;
        }
        struct RemoveTemporary {
            int directory;
            const std::string& name;
            bool active = true;
            ~RemoveTemporary() { if (active) ::unlinkat(directory, name.c_str(), 0); }
            bool remove() {
                if (::unlinkat(directory, name.c_str(), 0) < 0) return false;
                active = false;
                return true;
            }
        } cleanup{directory.get(), temporary};

        std::size_t written = 0;
        while (written < bytes.data.size()) {
            const auto size = ::write(file.get(), bytes.data.data() + written, bytes.data.size() - written);
            if (size > 0) written += static_cast<std::size_t>(size);
            else if (size == 0 || errno != EINTR) return io_error;
        }
        if (::fsync(file.get()) < 0 || !file.close()) return io_error;
        if (::linkat(directory.get(), temporary.c_str(), directory.get(), name.c_str(), 0) == 0)
            return cleanup.remove() && ::fsync(directory.get()) == 0 ? 0 : io_error;
        if (errno == EEXIST) {
            const auto existing = compare_existing(directory.get(), name, bytes);
            if (!cleanup.remove() || (existing == 1 && ::fsync(directory.get()) < 0)) return io_error;
            return existing;
        }
        return io_error;
    }
    return io_error;
}

std::int32_t write_file_atomic(std::string_view path, const Buffer& bytes) {
    if (!valid_file_path(path)) return io_error;
    const auto slash = path.rfind('/');
    const auto directory_name = slash == std::string_view::npos ? "." :
        slash == 0 ? "/" : std::string(path.substr(0, slash));
    const auto name = std::string(path.substr(slash == std::string_view::npos ? 0 : slash + 1));
    if (name.empty() || name == "." || name == "..") return io_error;
    const Fd directory(::open(directory_name.c_str(), O_DIRECTORY | O_RDONLY | O_CLOEXEC));
    if (directory.get() < 0) return io_error;

    static std::atomic<std::uint64_t> sequence{0};
    for (int tries = 0; tries < 64; ++tries) {
        const auto temporary = ".salus-write-" + std::to_string(::getpid()) + "-" +
                               std::to_string(sequence.fetch_add(1));
        if (temporary == name) continue;
        Fd file(::openat(directory.get(), temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600));
        if (file.get() < 0) {
            if (errno == EEXIST) continue;
            return io_error;
        }
        struct RemoveTemporary {
            int directory;
            const std::string& name;
            bool active = true;
            ~RemoveTemporary() { if (active) ::unlinkat(directory, name.c_str(), 0); }
        } cleanup{directory.get(), temporary};

        std::size_t written = 0;
        while (written < bytes.data.size()) {
            const auto size = ::write(file.get(), bytes.data.data() + written, bytes.data.size() - written);
            if (size > 0) written += static_cast<std::size_t>(size);
            else if (size == 0 || errno != EINTR) return io_error;
        }
        if (::fsync(file.get()) < 0 || !file.close()) return io_error;
        if (::renameat(directory.get(), temporary.c_str(), directory.get(), name.c_str()) < 0) return io_error;
        cleanup.active = false;
        if (::fsync(directory.get()) < 0) return io_error;
        return static_cast<std::int32_t>(written);
    }
    return io_error;
}

std::int32_t append_file(std::string_view path, const Buffer& bytes) {
    if (!valid_file_path(path)) return io_error;
    Fd file(::open(std::string(path).c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (file.get() < 0) return io_error;
    std::size_t written = 0;
    while (written < bytes.data.size()) {
        const auto size = ::write(file.get(), bytes.data.data() + written, bytes.data.size() - written);
        if (size > 0) written += static_cast<std::size_t>(size);
        else if (size == 0 || errno != EINTR) return io_error;
    }
    if (::fsync(file.get()) < 0 || !file.close()) return io_error;
    return static_cast<std::int32_t>(written);
}

std::int32_t file_exists(std::string_view path) {
    if (!valid_file_path(path)) return io_error;
    struct stat info{};
    if (::lstat(std::string(path).c_str(), &info) == 0) return 1;
    return (errno == ENOENT || errno == ENOTDIR) ? 0 : io_error;
}

std::int64_t file_size(std::string_view path) {
    if (!valid_file_path(path)) return -1;
    struct stat info{};
    if (::lstat(std::string(path).c_str(), &info) != 0 || !S_ISREG(info.st_mode)) return -1;
    return static_cast<std::int64_t>(info.st_size);
}

std::int32_t remove_file(std::string_view path) {
    if (!valid_file_path(path)) return io_error;
    return ::unlink(std::string(path).c_str()) == 0 ? 0 : io_error;
}

std::int32_t mkdir_all(std::string_view path) {
    if (!valid_file_path(path)) return io_error;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path), ec);
    return ec ? io_error : 0;
}

std::string list_dir(std::string_view path) {
    if (!valid_file_path(path)) throw Error("invalid directory path");
    DIR* dir = ::opendir(std::string(path).c_str());
    if (!dir) throw Error("cannot open directory");
    struct DirGuard {
        DIR* ptr;
        ~DirGuard() { if (ptr) ::closedir(ptr); }
    } guard{dir};
    std::vector<std::string> entries;
    while (struct dirent* entry = ::readdir(dir)) {
        const std::string_view name(entry->d_name);
        if (name == "." || name == "..") continue;
        if (!valid_utf8(name)) throw Error("directory entry name is not valid UTF-8");
        entries.emplace_back(name);
    }
    std::sort(entries.begin(), entries.end());
    std::string out;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += entries[i];
    }
    return out;
}

constexpr std::int32_t kUnicodeCharBase = 16777216;
std::atomic<bool> term_resized{false};
std::atomic<bool> term_session_active{false};
std::atomic<int> term_winch_write_fd{-1};

void handle_sigwinch(int) {
    const int saved_errno = errno;
    term_resized.store(true, std::memory_order_release);
    const int fd = term_winch_write_fd.load(std::memory_order_acquire);
    if (fd >= 0) {
        const char wake = 1;
        const auto ignored = ::write(fd, &wake, 1);
        (void)ignored;
    }
    errno = saved_errno;
}

bool configure_nonblocking_cloexec_fd(int fd) noexcept {
    const int fd_flags = ::fcntl(fd, F_GETFD);
    if (fd_flags < 0 || ::fcntl(fd, F_SETFD, fd_flags | FD_CLOEXEC) != 0) return false;
    const int fl_flags = ::fcntl(fd, F_GETFL);
    if (fl_flags < 0 || ::fcntl(fd, F_SETFL, fl_flags | O_NONBLOCK) != 0) return false;
    return true;
}

bool write_raw_stdout(const char* data, std::size_t size) {
    std::size_t written = 0;
    while (written < size) {
        const auto n = ::write(STDOUT_FILENO, data + written, size - written);
        if (n > 0) written += static_cast<std::size_t>(n);
        else if (n == 0 || errno != EINTR) return false;
    }
    return true;
}

struct TerminalSession : Resource {
    TerminalSession() : Resource(Kind::Terminal) {
        bool expected = false;
        if (!term_session_active.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
            throw Error("term::open failed: a terminal session is already active");

        struct InitGuard {
            TerminalSession& self;
            bool armed = true;
            bool raw_entered = false;
            ~InitGuard() noexcept {
                if (!armed) return;
                if (self.has_winch_) {
                    (void)::sigaction(SIGWINCH, &self.prev_winch_, nullptr);
                    self.has_winch_ = false;
                }
                term_winch_write_fd.store(-1, std::memory_order_release);
                self.close_winch_pipe();
                if (raw_entered) (void)::tcsetattr(STDIN_FILENO, TCSAFLUSH, &self.saved_);
                term_resized.store(false, std::memory_order_release);
                term_session_active.store(false, std::memory_order_release);
            }
        } guard{*this};

        if (!::isatty(STDIN_FILENO) || !::isatty(STDOUT_FILENO))
            throw Error("term::open requires an interactive TTY on stdin and stdout");
        if (::tcgetattr(STDIN_FILENO, &saved_) != 0)
            throw Error("term::open failed to read terminal attributes");

        struct termios raw = saved_;
        raw.c_iflag &= ~static_cast<tcflag_t>(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
        raw.c_lflag &= ~static_cast<tcflag_t>(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
        raw.c_cflag &= ~static_cast<tcflag_t>(CSIZE | PARENB);
        raw.c_cflag |= CS8;
        raw.c_cc[VMIN] = 1;
        raw.c_cc[VTIME] = 0;
        if (::tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0)
            throw Error("term::open failed to enter raw mode");
        guard.raw_entered = true;

        int pipe_fds[2]{-1, -1};
        if (::pipe(pipe_fds) != 0)
            throw Error("term::open failed to create signal wake pipe");
        winch_read_fd_ = pipe_fds[0];
        winch_write_fd_ = pipe_fds[1];
        if (!configure_nonblocking_cloexec_fd(winch_read_fd_) ||
            !configure_nonblocking_cloexec_fd(winch_write_fd_))
            throw Error("term::open failed to configure signal wake pipe");

        term_resized.store(false, std::memory_order_release);
        term_winch_write_fd.store(winch_write_fd_, std::memory_order_release);

        struct sigaction sa{};
        sa.sa_handler = handle_sigwinch;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0;
        if (::sigaction(SIGWINCH, &sa, &prev_winch_) == 0) has_winch_ = true;

        // 대체 화면 진입 + 커서 숨김 + 화면 소거 + 커서 홈
        static constexpr std::string_view enter_seq = "\x1b[?1049h\x1b[?25l\x1b[2J\x1b[H";
        write_raw_stdout(enter_seq.data(), enter_seq.size());
        active_ = true;
        guard.armed = false;
    }

    ~TerminalSession() override { restore(); }

    void restore() noexcept {
        if (!active_) return;
        if (has_winch_) {
            (void)::sigaction(SIGWINCH, &prev_winch_, nullptr);
            has_winch_ = false;
        }
        term_winch_write_fd.store(-1, std::memory_order_release);
        close_winch_pipe();
        static constexpr std::string_view leave_seq = "\x1b[0m\x1b[?25h\x1b[?1049l";
        write_raw_stdout(leave_seq.data(), leave_seq.size());
        (void)::tcsetattr(STDIN_FILENO, TCSAFLUSH, &saved_);
        term_resized.store(false, std::memory_order_release);
        active_ = false;
        term_session_active.store(false, std::memory_order_release);
    }

    std::int32_t cols() const {
        struct winsize ws{};
        if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
            return std::clamp<std::int32_t>(ws.ws_col, 1, 1000);
        return 80;
    }

    std::int32_t rows() const {
        struct winsize ws{};
        if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0)
            return std::clamp<std::int32_t>(ws.ws_row, 1, 500);
        return 24;
    }

    std::int32_t write_buffer(const Buffer& buffer) const {
        if (buffer.data.empty()) return 0;
        const bool ok = write_raw_stdout(reinterpret_cast<const char*>(buffer.data.data()), buffer.data.size());
        return ok ? static_cast<std::int32_t>(buffer.data.size()) : -1;
    }

    std::int32_t read_event(std::int32_t timeout_ms) {
        if (consume_winch()) return 2000;

        unsigned char first = 0;
        if (pending_byte_ >= 0) {
            first = static_cast<unsigned char>(pending_byte_);
            pending_byte_ = -1;
        } else {
            const std::int32_t clamped = std::clamp<std::int32_t>(timeout_ms, 0, 60000);
            const auto deadline_at = Clock::now() + std::chrono::milliseconds(clamped);
            for (;;) {
                int wait_ms = 0;
                if (clamped > 0) {
                    const auto now = Clock::now();
                    if (now < deadline_at) {
                        wait_ms = static_cast<int>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(deadline_at - now).count());
                        if (wait_ms == 0) wait_ms = 1;
                    }
                }
                struct pollfd pfds[2]{};
                pfds[0].fd = STDIN_FILENO;
                pfds[0].events = POLLIN;
                const nfds_t nfds = winch_read_fd_ >= 0 ? 2 : 1;
                if (nfds == 2) {
                    pfds[1].fd = winch_read_fd_;
                    pfds[1].events = POLLIN;
                }
                const int ready = ::poll(pfds, nfds, wait_ms);
                if (ready < 0) {
                    if (errno == EINTR) {
                        if (consume_winch()) return 2000;
                        if (Clock::now() < deadline_at) continue;
                        return 0;
                    }
                    return -1;
                }
                if (ready == 0) {
                    if (consume_winch()) return 2000;
                    return 0;
                }
                if ((nfds == 2 && (pfds[1].revents & POLLIN) != 0) ||
                    term_resized.load(std::memory_order_acquire)) {
                    if (consume_winch()) return 2000;
                }
                if ((pfds[0].revents & POLLIN) != 0) {
                    const auto got = ::read(STDIN_FILENO, &first, 1);
                    if (got == 1) break;
                    if (got < 0 && errno == EINTR) {
                        if (consume_winch()) return 2000;
                        if (Clock::now() < deadline_at) continue;
                        return 0;
                    }
                    return -1;
                }
                if ((pfds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) return -1;
                if (Clock::now() >= deadline_at) return 0;
            }
        }

        if (first == 0x03) return 1099; // Ctrl-C
        if (first == 0x0d || first == 0x0a) return 1001; // Enter
        if (first == 0x09) return 1003; // Tab
        if (first == 0x7f || first == 0x08) return 1004; // Backspace
        if (first >= 32 && first <= 126) return static_cast<std::int32_t>(first);
        if (first == 0x1b) return read_escape_sequence();
        if (first >= 0xc2 && first <= 0xf4) return read_utf8_scalar(first);
        return 0;
    }

private:
    void close_winch_pipe() noexcept {
        if (winch_read_fd_ >= 0) {
            (void)::close(winch_read_fd_);
            winch_read_fd_ = -1;
        }
        if (winch_write_fd_ >= 0) {
            (void)::close(winch_write_fd_);
            winch_write_fd_ = -1;
        }
    }

    bool consume_winch() noexcept {
        bool drained = false;
        if (winch_read_fd_ >= 0) {
            char buf[64]{};
            for (;;) {
                const auto n = ::read(winch_read_fd_, buf, sizeof(buf));
                if (n > 0) {
                    drained = true;
                } else if (n < 0 && errno == EINTR) {
                    continue;
                } else {
                    break;
                }
            }
        }
        const bool flag = term_resized.exchange(false, std::memory_order_acq_rel);
        return drained || flag;
    }

    int read_stdin_byte_timed(int timeout_ms, unsigned char& out) {
        if (pending_byte_ >= 0) {
            out = static_cast<unsigned char>(pending_byte_);
            pending_byte_ = -1;
            return 1;
        }
        const auto deadline_at = Clock::now() + std::chrono::milliseconds(std::max(0, timeout_ms));
        for (;;) {
            int wait_ms = 0;
            if (timeout_ms > 0) {
                const auto now = Clock::now();
                if (now < deadline_at) {
                    wait_ms = static_cast<int>(
                        std::chrono::duration_cast<std::chrono::milliseconds>(deadline_at - now).count());
                    if (wait_ms == 0) wait_ms = 1;
                }
            }
            struct pollfd pfd{};
            pfd.fd = STDIN_FILENO;
            pfd.events = POLLIN;
            const int ready = ::poll(&pfd, 1, wait_ms);
            if (ready < 0) {
                if (errno == EINTR && Clock::now() < deadline_at) continue;
                return errno == EINTR ? 0 : -1;
            }
            if (ready == 0) return 0;
            if ((pfd.revents & POLLIN) != 0) {
                const auto n = ::read(STDIN_FILENO, &out, 1);
                if (n == 1) return 1;
                if (n < 0 && errno == EINTR) continue;
                return -1;
            }
            if ((pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) return -1;
            return 0;
        }
    }

    std::int32_t read_escape_sequence() {
        unsigned char b1 = 0;
        if (read_stdin_byte_timed(25, b1) <= 0) return 1002; // standalone Esc

        if (b1 == '[') {
            char params[64]{};
            std::size_t param_len = 0;
            bool overflow = false;
            unsigned char final_b = 0;
            bool have_final = false;
            for (int count = 0; count < 128; ++count) {
                unsigned char ch = 0;
                if (read_stdin_byte_timed(25, ch) <= 0) return 0;
                if (ch >= 0x40 && ch <= 0x7e) {
                    final_b = ch;
                    have_final = true;
                    break;
                }
                if (ch < 0x20 || ch >= 0x7f) {
                    pending_byte_ = static_cast<int>(ch);
                    return 0;
                }
                if (param_len < sizeof(params) - 1) params[param_len++] = static_cast<char>(ch);
                else overflow = true;
            }
            if (!have_final || overflow) return 0;
            const std::string_view p(params, param_len);
            if (p.empty()) {
                if (final_b == 'A') return 1010; // Up
                if (final_b == 'B') return 1011; // Down
                if (final_b == 'D') return 1012; // Left
                if (final_b == 'C') return 1013; // Right
                if (final_b == 'H') return 1022; // Home
                if (final_b == 'F') return 1023; // End
                return 0;
            }
            if (final_b == '~') {
                if (p == "1" || p == "7") return 1022; // Home
                if (p == "3") return 1005;              // Delete
                if (p == "4" || p == "8") return 1023; // End
                if (p == "5") return 1020;              // PgUp
                if (p == "6") return 1021;              // PgDn
            }
            return 0;
        }

        if (b1 == 'O') {
            std::size_t param_len = 0;
            unsigned char final_b = 0;
            bool have_final = false;
            for (int count = 0; count < 16; ++count) {
                unsigned char ch = 0;
                if (read_stdin_byte_timed(25, ch) <= 0) return 0;
                if (ch >= 0x40 && ch <= 0x7e) {
                    final_b = ch;
                    have_final = true;
                    break;
                }
                if (ch < 0x30 || ch > 0x3f) {
                    pending_byte_ = static_cast<int>(ch);
                    return 0;
                }
                ++param_len;
            }
            if (!have_final || param_len > 0) return 0;
            if (final_b == 'A') return 1010; // Up
            if (final_b == 'B') return 1011; // Down
            if (final_b == 'D') return 1012; // Left
            if (final_b == 'C') return 1013; // Right
            if (final_b == 'H') return 1022; // Home
            if (final_b == 'F') return 1023; // End
            return 0;
        }

        if (b1 == ']' || b1 == 'P' || b1 == '_' || b1 == '^') {
            bool prev_esc = false;
            for (int count = 0; count < 256; ++count) {
                unsigned char ch = 0;
                if (read_stdin_byte_timed(25, ch) <= 0) break;
                if (b1 == ']' && ch == 0x07) break;
                if (prev_esc && ch == '\\') break;
                prev_esc = (ch == 0x1b);
            }
            return 0;
        }

        if (b1 == 0x1b || b1 == 0x03) {
            pending_byte_ = static_cast<int>(b1);
            return 1002;
        }

        if (b1 >= 0xc2 && b1 <= 0xf4) {
            const int cont_len = b1 < 0xe0 ? 1 : (b1 < 0xf0 ? 2 : 3);
            for (int k = 0; k < cont_len; ++k) {
                unsigned char ch = 0;
                if (read_stdin_byte_timed(25, ch) <= 0) break;
                if ((ch & 0xc0) != 0x80) {
                    pending_byte_ = static_cast<int>(ch);
                    break;
                }
            }
        }
        return 0;
    }

    std::int32_t read_utf8_scalar(unsigned char first) {
        const int expected_cont = first < 0xe0 ? 1 : (first < 0xf0 ? 2 : 3);
        std::uint32_t cp = first < 0xe0 ? static_cast<std::uint32_t>(first & 0x1f)
                           : (first < 0xf0 ? static_cast<std::uint32_t>(first & 0x0f)
                                           : static_cast<std::uint32_t>(first & 0x07));
        for (int i = 0; i < expected_cont; ++i) {
            unsigned char cont = 0;
            if (read_stdin_byte_timed(25, cont) <= 0) return 0;
            if ((cont & 0xc0) != 0x80) {
                pending_byte_ = static_cast<int>(cont);
                return 0;
            }
            cp = (cp << 6) | static_cast<std::uint32_t>(cont & 0x3f);
        }
        const std::uint32_t min_cp = expected_cont == 1 ? 0x80u : (expected_cont == 2 ? 0x800u : 0x10000u);
        if (cp < min_cp || cp > 0x10ffffu || (cp >= 0xd800u && cp <= 0xdfffu)) return 0;
        if (cp >= 0x80u && cp <= 0x9fu) return 0;
        return kUnicodeCharBase + static_cast<std::int32_t>(cp);
    }

    struct termios saved_{};
    struct sigaction prev_winch_{};
    bool has_winch_ = false;
    bool active_ = false;
    int winch_read_fd_ = -1;
    int winch_write_fd_ = -1;
    int pending_byte_ = -1;
};

std::unique_ptr<Resource> open_terminal() {
    return std::make_unique<TerminalSession>();
}
#endif

struct StrMapResource : Resource {
    static constexpr std::size_t max_entries = 65536;
    StrMapResource() : Resource(Kind::StrMap) {}
    std::map<std::string, std::string> entries;
};

namespace json_impl {

constexpr int max_depth = 32;

struct Value {
    enum class Type { Null, Bool, Int, Float, String, Array, Object } type = Type::Null;
    bool boolean = false;
    std::int64_t integer = 0;
    std::string str;
    std::vector<Value> arr;
    std::map<std::string, Value> obj;
};

class Parser {
public:
    explicit Parser(std::string_view src) : src_(src) {}

    bool parse(Value& out) {
        skip_ws();
        if (!parse_value(out, 0)) return false;
        skip_ws();
        return pos_ == src_.size();
    }

private:
    void skip_ws() {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }

    bool parse_value(Value& out, int depth) {
        if (depth > max_depth || pos_ >= src_.size()) return false;
        const char c = src_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"') {
            out.type = Value::Type::String;
            return parse_string(out.str);
        }
        if (c == 't' && src_.substr(pos_).starts_with("true")) {
            pos_ += 4;
            out.type = Value::Type::Bool;
            out.boolean = true;
            return true;
        }
        if (c == 'f' && src_.substr(pos_).starts_with("false")) {
            pos_ += 5;
            out.type = Value::Type::Bool;
            out.boolean = false;
            return true;
        }
        if (c == 'n' && src_.substr(pos_).starts_with("null")) {
            pos_ += 4;
            out.type = Value::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
        return false;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= src_.size() || src_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < src_.size()) {
            const unsigned char ch = static_cast<unsigned char>(src_[pos_++]);
            if (ch == '"') return true;
            if (ch < 0x20) return false;
            if (ch != '\\') {
                out.push_back(static_cast<char>(ch));
                continue;
            }
            if (pos_ >= src_.size()) return false;
            const char esc = src_[pos_++];
            switch (esc) {
            case '"': out.push_back('"'); break;
            case '\\': out.push_back('\\'); break;
            case '/': out.push_back('/'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'u': {
                auto parse_hex4 = [&](std::uint32_t& code_unit) -> bool {
                    if (pos_ + 4 > src_.size()) return false;
                    code_unit = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = src_[pos_++];
                        code_unit <<= 4;
                        if (h >= '0' && h <= '9') code_unit |= static_cast<std::uint32_t>(h - '0');
                        else if (h >= 'a' && h <= 'f') code_unit |= static_cast<std::uint32_t>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') code_unit |= static_cast<std::uint32_t>(h - 'A' + 10);
                        else return false;
                    }
                    return true;
                };
                std::uint32_t cp = 0;
                if (!parse_hex4(cp)) return false;
                // Reject embedded NUL (\u0000) to preserve C-ABI string integrity.
                if (cp == 0) return false;
                // Reject unpaired low surrogate.
                if (cp >= 0xDC00 && cp <= 0xDFFF) return false;
                // Combine UTF-16 surrogate pair into a valid Unicode scalar value.
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (pos_ + 6 > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1] != 'u') return false;
                    pos_ += 2;
                    std::uint32_t lo = 0;
                    if (!parse_hex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                }
                if (cp < 0x80) {
                    out.push_back(static_cast<char>(cp));
                } else if (cp < 0x800) {
                    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                } else if (cp < 0x10000) {
                    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                } else {
                    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                }
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool parse_number(Value& out) {
        const std::size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        if (pos_ >= src_.size()) return false;
        if (src_[pos_] == '0') {
            ++pos_;
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        } else {
            return false;
        }
        bool is_float = false;
        if (pos_ < src_.size() && src_[pos_] == '.') {
            is_float = true;
            ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            is_float = true;
            ++pos_;
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) ++pos_;
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return false;
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') ++pos_;
        }
        if (is_float) {
            out.type = Value::Type::Float;
            out.str = std::string(src_.substr(start, pos_ - start));
            return true;
        }
        std::int64_t val = 0;
        const auto token = src_.substr(start, pos_ - start);
        const auto [end, ec] = std::from_chars(token.data(), token.data() + token.size(), val);
        if (ec == std::errc::result_out_of_range && end == token.data() + token.size()) {
            out.type = Value::Type::Float;
            out.str = std::string(token);
            return true;
        }
        if (ec != std::errc{} || end != token.data() + token.size()) return false;
        out.type = Value::Type::Int;
        out.integer = val;
        return true;
    }

    bool parse_array(Value& out, int depth) {
        ++pos_; // '['
        out.type = Value::Type::Array;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') { ++pos_; return true; }
        for (;;) {
            Value elem;
            if (!parse_value(elem, depth)) return false;
            out.arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == ']') { ++pos_; return true; }
            if (src_[pos_] != ',') return false;
            ++pos_;
            skip_ws();
        }
    }

    bool parse_object(Value& out, int depth) {
        ++pos_; // '{'
        out.type = Value::Type::Object;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') { ++pos_; return true; }
        for (;;) {
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') return false;
            ++pos_;
            skip_ws();
            Value val;
            if (!parse_value(val, depth)) return false;
            // Reject duplicate JSON object keys to eliminate cross-parser divergence (L-7).
            if (!out.obj.emplace(std::move(key), std::move(val)).second) return false;
            skip_ws();
            if (pos_ >= src_.size()) return false;
            if (src_[pos_] == '}') { ++pos_; return true; }
            if (src_[pos_] != ',') return false;
            ++pos_;
            skip_ws();
        }
    }

    std::string_view src_;
    std::size_t pos_ = 0;
};

const Value* lookup_path(const Value& root, std::string_view path) {
    if (path.empty()) return nullptr;
    const Value* cur = &root;
    while (!path.empty()) {
        const auto dot = path.find('.');
        const auto seg = dot == std::string_view::npos ? path : path.substr(0, dot);
        if (cur->type == Value::Type::Object) {
            const auto it = cur->obj.find(std::string(seg));
            if (it == cur->obj.end()) return nullptr;
            cur = &it->second;
        } else if (cur->type == Value::Type::Array) {
            if (seg.empty()) return nullptr;
            std::size_t idx = 0;
            for (const char ch : seg) {
                if (ch < '0' || ch > '9') return nullptr;
                idx = idx * 10 + static_cast<std::size_t>(ch - '0');
                if (idx >= cur->arr.size()) return nullptr;
            }
            cur = &cur->arr[idx];
        } else {
            return nullptr;
        }
        if (dot == std::string_view::npos) break;
        path.remove_prefix(dot + 1);
    }
    return cur;
}

std::string escape_string(std::string_view input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char c : input) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                static constexpr char hex[] = "0123456789abcdef";
                out += "\\u00";
                out.push_back(hex[(c >> 4) & 0xF]);
                out.push_back(hex[c & 0xF]);
            } else {
                out.push_back(static_cast<char>(c));
            }
            break;
        }
    }
    return out;
}

} // namespace json_impl

struct ProgramArgsState {
    std::mutex mutex;
    std::vector<std::string> args;
};

ProgramArgsState& program_args_state() {
    static auto* const state = new ProgramArgsState();
    return *state;
}

#ifndef _WIN32
class AcceptAsyncOp final : public AsyncOp {
public:
    AcceptAsyncOp(Socket& listener, std::int32_t timeout)
        : listener_(listener), end_(deadline(timeout)) {}

    PollStep advance(std::int32_t io_status) override {
        if (io_status != 0) {
            throw Error(io_status == io_timeout ? "loopback TCP accept timed out" : "loopback TCP accept failed");
        }
        for (;;) {
            const int fd = ::accept(listener_.descriptor.get(), nullptr, nullptr);
            if (fd >= 0) {
                return {true, {0, std::make_unique<Socket>(Kind::Stream, configure(Fd(fd)))}, -1, false, {}};
            }
            if (errno == EINTR) continue;
            if (retryable(errno)) {
                return {false, {}, listener_.descriptor.get(), false, end_};
            }
            if (errno != ECONNABORTED
#ifdef EPROTO
                && errno != EPROTO
#endif
            ) {
                throw Error("loopback TCP accept failed");
            }
            if (Clock::now() >= end_) throw Error("loopback TCP accept timed out");
            return {false, {}, listener_.descriptor.get(), false, end_};
        }
    }

private:
    Socket& listener_;
    Deadline end_;
};

class ConnectAsyncOp final : public AsyncOp {
public:
    ConnectAsyncOp(std::int32_t port, std::int32_t timeout, bool recover)
        : recover_(recover), address_(loopback(port)), end_(deadline(timeout)),
          fd_(configure(Fd(::socket(AF_INET, SOCK_STREAM, 0)))) {
        if (port == 0) throw Error("TCP connect requires a nonzero port");
    }

    PollStep advance(std::int32_t io_status) override {
        auto fail_or_recover = [&](std::int32_t status, const char* msg) -> PollStep {
            if (!recover_) throw Error(msg);
            return {true, {0, make_failed_socket(status)}, -1, false, {}};
        };
        if (connecting_) {
            if (io_status == io_timeout) return fail_or_recover(io_timeout, "loopback TCP connect timed out");
            if (io_status != 0) return fail_or_recover(io_error, "loopback TCP connect failed");
            const auto err = check_so_error(fd_.get());
            if (err != 0) return fail_or_recover(err, "loopback TCP connect failed");
            return {true, {0, std::make_unique<Socket>(Kind::Stream, std::move(fd_))}, -1, false, {}};
        }
        if (::connect(fd_.get(), reinterpret_cast<const sockaddr*>(&address_), sizeof(address_)) < 0) {
            if (errno == ETIMEDOUT) return fail_or_recover(io_timeout, "loopback TCP connect failed");
            if (errno != EINPROGRESS && errno != EINTR) {
                return fail_or_recover(io_error, "loopback TCP connect failed");
            }
            connecting_ = true;
            return {false, {}, fd_.get(), true, end_};
        }
        return {true, {0, std::make_unique<Socket>(Kind::Stream, std::move(fd_))}, -1, false, {}};
    }

private:
    bool recover_;
    sockaddr_in address_;
    Deadline end_;
    Fd fd_;
    bool connecting_ = false;
};

struct DnsResolveState {
    std::mutex mu;
    bool done = false;
    bool cancelled = false;
    int gai_rc = 0;
    addrinfo* addrs = nullptr;
    int notify_write_fd = -1;
};

class DnsResolverPool {
public:
    static DnsResolverPool& instance() {
        static DnsResolverPool pool;
        return pool;
    }

    void submit(std::string host, std::string port, std::shared_ptr<DnsResolveState> state) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (stopping_) {
                std::lock_guard<std::mutex> slk(state->mu);
                state->gai_rc = EAI_FAIL;
                state->done = true;
                if (state->notify_write_fd >= 0) {
                    const char b = 1;
                    if (::write(state->notify_write_fd, &b, 1) < 0) {}
                    ::close(std::exchange(state->notify_write_fd, -1));
                }
                return;
            }
            if (workers_.empty()) {
                constexpr std::size_t worker_count = 2;
                workers_.reserve(worker_count);
                for (std::size_t i = 0; i < worker_count; ++i) {
                    workers_.emplace_back([this] { worker_loop(); });
                }
            }
            queue_.push_back({std::move(host), std::move(port), std::move(state)});
        }
        cv_.notify_one();
    }

    ~DnsResolverPool() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto& t : workers_) {
            if (t.joinable()) t.join();
        }
    }

private:
    struct Job {
        std::string host;
        std::string port;
        std::shared_ptr<DnsResolveState> state;
    };

    void worker_loop() {
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty()) return;
                job = std::move(queue_.front());
                queue_.pop_front();
            }
            addrinfo hints{};
            hints.ai_family = AF_UNSPEC;
            hints.ai_socktype = SOCK_STREAM;
            addrinfo* res = nullptr;
            const int rc = ::getaddrinfo(job.host.c_str(), job.port.c_str(), &hints, &res);
            std::lock_guard<std::mutex> slk(job.state->mu);
            if (job.state->cancelled) {
                if (res) ::freeaddrinfo(res);
                continue;
            }
            job.state->gai_rc = rc;
            job.state->addrs = (rc == 0) ? res : nullptr;
            if (rc != 0 && res) ::freeaddrinfo(res);
            job.state->done = true;
            if (job.state->notify_write_fd >= 0) {
                const char b = 1;
                if (::write(job.state->notify_write_fd, &b, 1) < 0) {}
                ::close(std::exchange(job.state->notify_write_fd, -1));
            }
        }
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> queue_;
    std::vector<std::thread> workers_;
    bool stopping_ = false;
};

std::int32_t resolve_tcp_addr_bounded(const std::string& host_str, const std::string& port_str,
                                      std::chrono::steady_clock::time_point end, addrinfo** out_res) {
    *out_res = nullptr;
    if (std::chrono::steady_clock::now() >= end) return io_timeout;
    addrinfo numeric_hints{};
    numeric_hints.ai_family = AF_UNSPEC;
    numeric_hints.ai_socktype = SOCK_STREAM;
    numeric_hints.ai_flags = AI_NUMERICHOST;
    addrinfo* num_res = nullptr;
    if (::getaddrinfo(host_str.c_str(), port_str.c_str(), &numeric_hints, &num_res) == 0 && num_res) {
        *out_res = num_res;
        return 0;
    }
    if (num_res) ::freeaddrinfo(num_res);

    int fds[2]{-1, -1};
    if (::pipe(fds) != 0) return io_error;
    Fd read_fd(fds[0]);
    Fd write_fd(fds[1]);
    if (::fcntl(read_fd.get(), F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(read_fd.get(), F_SETFL, O_NONBLOCK) < 0 ||
        ::fcntl(write_fd.get(), F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(write_fd.get(), F_SETFL, O_NONBLOCK) < 0) {
        return io_error;
    }
    auto state = std::make_shared<DnsResolveState>();
    state->notify_write_fd = write_fd.release();
    DnsResolverPool::instance().submit(host_str, port_str, state);
    const std::int32_t waited = wait_for(read_fd.get(), POLLIN, end);
    std::lock_guard<std::mutex> lk(state->mu);
    if (!state->done) {
        state->cancelled = true;
        if (state->notify_write_fd >= 0) {
            ::close(std::exchange(state->notify_write_fd, -1));
        }
        return (waited == io_timeout) ? io_timeout : io_error;
    }
    if (state->gai_rc != 0 || !state->addrs) {
        if (state->addrs) {
            ::freeaddrinfo(state->addrs);
            state->addrs = nullptr;
        }
        return io_error;
    }
    *out_res = state->addrs;
    state->addrs = nullptr;
    return 0;
}

class ConnectAddrAsyncOp final : public AsyncOp {
public:
    ConnectAddrAsyncOp(std::string_view host, std::int32_t port, std::int32_t timeout, bool recover)
        : recover_(recover), end_(deadline(timeout)) {
        if (port <= 0 || port > 65535) throw Error("TCP connect requires a port in 1..65535");
        if (host.empty() || host.size() > 255 || host.find('\0') != std::string_view::npos)
            throw Error("TCP connect host is invalid");
        addrinfo numeric_hints{};
        numeric_hints.ai_family = AF_UNSPEC;
        numeric_hints.ai_socktype = SOCK_STREAM;
        numeric_hints.ai_flags = AI_NUMERICHOST;
        const std::string host_str(host);
        const std::string port_str = std::to_string(port);
        if (::getaddrinfo(host_str.c_str(), port_str.c_str(), &numeric_hints, &addrs_) == 0 && addrs_) {
            cur_ai_ = addrs_;
            return;
        }
        if (addrs_) {
            ::freeaddrinfo(addrs_);
            addrs_ = nullptr;
        }
        int fds[2]{-1, -1};
        if (::pipe(fds) != 0) throw Error("cannot create DNS notification pipe");
        Fd read_fd(fds[0]);
        Fd write_fd(fds[1]);
        if (::fcntl(read_fd.get(), F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(read_fd.get(), F_SETFL, O_NONBLOCK) < 0 ||
            ::fcntl(write_fd.get(), F_SETFD, FD_CLOEXEC) < 0 || ::fcntl(write_fd.get(), F_SETFL, O_NONBLOCK) < 0) {
            throw Error("cannot configure DNS notification pipe");
        }
        notify_read_fd_ = std::move(read_fd);
        resolve_state_ = std::make_shared<DnsResolveState>();
        resolve_state_->notify_write_fd = write_fd.release();
        resolving_ = true;
        DnsResolverPool::instance().submit(host_str, port_str, resolve_state_);
    }

    ~ConnectAddrAsyncOp() override {
        cancel_resolve();
        if (addrs_) ::freeaddrinfo(addrs_);
    }

    PollStep advance(std::int32_t io_status) override {
        if (resolving_) {
            if (!dns_polled_) {
                {
                    std::lock_guard<std::mutex> lk(resolve_state_->mu);
                    if (resolve_state_->done) {
                        absorb_resolved_locked();
                    }
                }
                if (resolving_) {
                    dns_polled_ = true;
                    return {false, {}, notify_read_fd_.get(), false, end_};
                }
            } else if (io_status == io_timeout) {
                cancel_resolve();
                if (!recover_) throw Error("TCP connect timed out");
                return {true, {0, make_failed_socket(io_timeout)}, -1, false, {}};
            } else if (io_status != 0) {
                cancel_resolve();
                resolve_failed_ = true;
            } else {
                std::lock_guard<std::mutex> lk(resolve_state_->mu);
                if (!resolve_state_->done) {
                    return {false, {}, notify_read_fd_.get(), false, end_};
                }
                absorb_resolved_locked();
            }
        }
        if (resolve_failed_) {
            if (!recover_) throw Error("cannot resolve TCP host");
            return {true, {0, make_failed_socket(io_error)}, -1, false, {}};
        }
        if (connecting_) {
            connecting_ = false;
            if (io_status == io_timeout) {
                last_status_ = io_timeout;
                cur_fd_ = Fd(-1);
                cur_ai_ = nullptr; // Do not try more addresses after timeout, matching connect_addr.
            } else if (io_status != 0) {
                last_status_ = io_error;
                cur_fd_ = Fd(-1);
                cur_ai_ = cur_ai_ ? cur_ai_->ai_next : nullptr;
            } else {
                const auto err = check_so_error(cur_fd_.get());
                if (err != 0) {
                    last_status_ = err;
                    cur_fd_ = Fd(-1);
                    cur_ai_ = cur_ai_ ? cur_ai_->ai_next : nullptr;
                } else {
                    return {true, {0, std::make_unique<Socket>(Kind::Stream, std::move(cur_fd_))}, -1, false, {}};
                }
            }
        }
        while (cur_ai_ != nullptr) {
            int raw = ::socket(cur_ai_->ai_family, cur_ai_->ai_socktype, cur_ai_->ai_protocol);
            if (raw < 0) {
                cur_ai_ = cur_ai_->ai_next;
                continue;
            }
            cur_fd_ = configure(Fd(raw));
            if (::connect(cur_fd_.get(), cur_ai_->ai_addr, cur_ai_->ai_addrlen) < 0) {
                if (errno == ETIMEDOUT) {
                    last_status_ = io_timeout;
                    cur_fd_ = Fd(-1);
                    cur_ai_ = cur_ai_->ai_next;
                    continue;
                }
                if (errno != EINPROGRESS && errno != EINTR) {
                    last_status_ = io_error;
                    cur_fd_ = Fd(-1);
                    cur_ai_ = cur_ai_->ai_next;
                    continue;
                }
                connecting_ = true;
                return {false, {}, cur_fd_.get(), true, end_};
            }
            return {true, {0, std::make_unique<Socket>(Kind::Stream, std::move(cur_fd_))}, -1, false, {}};
        }
        if (!recover_) throw Error(last_status_ == io_timeout ? "TCP connect timed out" : "TCP connect failed");
        return {true, {0, make_failed_socket(last_status_)}, -1, false, {}};
    }

private:
    void absorb_resolved_locked() {
        addrs_ = std::exchange(resolve_state_->addrs, nullptr);
        if (resolve_state_->gai_rc != 0 || !addrs_) resolve_failed_ = true;
        else cur_ai_ = addrs_;
        if (resolve_state_->notify_write_fd >= 0) {
            ::close(std::exchange(resolve_state_->notify_write_fd, -1));
        }
        notify_read_fd_ = Fd(-1);
        resolving_ = false;
    }

    void cancel_resolve() {
        if (resolve_state_) {
            std::lock_guard<std::mutex> lk(resolve_state_->mu);
            resolve_state_->cancelled = true;
            if (resolve_state_->notify_write_fd >= 0) {
                ::close(std::exchange(resolve_state_->notify_write_fd, -1));
            }
            if (resolve_state_->addrs) {
                ::freeaddrinfo(std::exchange(resolve_state_->addrs, nullptr));
            }
        }
        notify_read_fd_ = Fd(-1);
        resolving_ = false;
    }

    bool recover_;
    Deadline end_;
    addrinfo* addrs_ = nullptr;
    addrinfo* cur_ai_ = nullptr;
    Fd cur_fd_{-1};
    Fd notify_read_fd_{-1};
    std::shared_ptr<DnsResolveState> resolve_state_;
    bool resolving_ = false;
    bool dns_polled_ = false;
    bool resolve_failed_ = false;
    bool connecting_ = false;
    std::int32_t last_status_ = io_error;
};

class ReadAsyncOp final : public AsyncOp {
public:
    ReadAsyncOp(Socket& stream, Buffer& buffer, std::int32_t count, std::int32_t timeout)
        : stream_(stream), buffer_(buffer), count_(count), end_(deadline(timeout)) {
        if (count_ <= 0) throw Error("TCP read count must be positive");
    }

    PollStep advance(std::int32_t io_status) override {
        if (count_ > buffer_.remaining()) return {true, {no_capacity, {}}, -1, false, {}};
        if (stream_.failed) return {true, {io_error, {}}, -1, false, {}};
        if (io_status != 0) return {true, {io_status, {}}, -1, false, {}};
        const auto before = buffer_.data.size();
        buffer_.data.resize(before + static_cast<std::size_t>(count_));
        for (;;) {
            const auto got = ::recv(stream_.descriptor.get(), buffer_.data.data() + before, count_, 0);
            if (got >= 0) {
                buffer_.data.resize(before + static_cast<std::size_t>(got));
                return {true, {static_cast<std::int32_t>(got), {}}, -1, false, {}};
            }
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                buffer_.data.resize(before);
                return {false, {}, stream_.descriptor.get(), false, end_};
            }
            buffer_.data.resize(before);
            return {true, {io_error, {}}, -1, false, {}};
        }
    }

private:
    Socket& stream_;
    Buffer& buffer_;
    std::int32_t count_;
    Deadline end_;
};

class WriteAsyncOp final : public AsyncOp {
public:
    WriteAsyncOp(Socket& stream, const Buffer& buffer, std::int32_t timeout)
        : stream_(stream), buffer_(buffer), end_(deadline(timeout)) {}

    PollStep advance(std::int32_t io_status) override {
        if (stream_.failed) return {true, {io_error, {}}, -1, false, {}};
        if (io_status != 0) {
            if (sent_ > 0 || io_status == io_error) stream_.failed = true;
            return {true, {io_status, {}}, -1, false, {}};
        }
        while (sent_ < buffer_.data.size()) {
#ifdef MSG_NOSIGNAL
            constexpr int flags = MSG_NOSIGNAL;
#else
            constexpr int flags = 0;
#endif
            const auto count = ::send(
                stream_.descriptor.get(), buffer_.data.data() + sent_, buffer_.data.size() - sent_, flags);
            if (count > 0) {
                sent_ += static_cast<std::size_t>(count);
            } else if (count == 0) {
                stream_.failed = true;
                return {true, {io_error, {}}, -1, false, {}};
            } else if (errno == EINTR) {
                continue;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return {false, {}, stream_.descriptor.get(), true, end_};
            } else {
                stream_.failed = true;
                return {true, {io_error, {}}, -1, false, {}};
            }
        }
        return {true, {static_cast<std::int32_t>(sent_), {}}, -1, false, {}};
    }

private:
    Socket& stream_;
    const Buffer& buffer_;
    Deadline end_;
    std::size_t sent_ = 0;
};
#endif // _WIN32

} // namespace

void set_program_args(std::vector<std::string> args) {
    auto& state = program_args_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.args = std::move(args);
}

Result call(Op op, const Scalars& ints, const Resources& objects, std::string_view text, std::string_view extra) {
    switch (op) {
    case Op::BytesNew:
    case Op::BytesFromText: {
        const auto limit = ints[op == Op::BytesNew ? 0 : 1];
        if (limit < 0 || limit > max_buffer) throw Error("binary buffer capacity must be in 0..16777216");
        if (text.size() > static_cast<std::size_t>(limit)) throw Error("text exceeds binary buffer capacity");
        return {0, std::make_unique<Buffer>(limit, text)};
    }
    case Op::BytesLen:
        return {static_cast<std::int32_t>(resource<Buffer>(objects[0], Kind::Bytes).data.size()), {}};
    case Op::BytesGet: {
        auto& data = resource<Buffer>(objects[0], Kind::Bytes).data;
        if (ints[1] < 0 || static_cast<std::size_t>(ints[1]) >= data.size()) throw Error("binary buffer index out of bounds");
        return {data[static_cast<std::size_t>(ints[1])], {}};
    }
    case Op::BytesPush: {
        auto& buffer = resource<Buffer>(objects[0], Kind::Bytes);
        if (ints[1] < 0 || ints[1] > 255) throw Error("byte must be in 0..255");
        if (buffer.remaining() == 0) throw Error("binary buffer capacity exceeded");
        buffer.data.push_back(static_cast<std::uint8_t>(ints[1]));
        return {};
    }
    case Op::BytesToText: {
        const auto& data = resource<Buffer>(objects[0], Kind::Bytes).data;
        std::string value(data.begin(), data.end());
        if (!valid_utf8(value)) throw Error("binary buffer is not valid UTF-8");
        return {0, {}, std::move(value)};
    }
    case Op::BytesIsValidUtf8: {
        const auto& data = resource<Buffer>(objects[0], Kind::Bytes).data;
        std::string_view view(reinterpret_cast<const char*>(data.data()), data.size());
        return {valid_utf8(view) ? 1 : 0, {}};
    }
    case Op::BytesClear:
        resource<Buffer>(objects[0], Kind::Bytes).data.clear();
        return {};
    case Op::EnvArgCount: {
        auto& state = program_args_state();
        std::lock_guard<std::mutex> lock(state.mutex);
        return {static_cast<std::int32_t>(state.args.size()), {}};
    }
    case Op::EnvArg: {
        auto& state = program_args_state();
        std::lock_guard<std::mutex> lock(state.mutex);
        if (ints[0] < 0 || static_cast<std::size_t>(ints[0]) >= state.args.size())
            throw Error("program argument index out of bounds");
        const std::string& arg = state.args[static_cast<std::size_t>(ints[0])];
        if (!valid_utf8(arg)) throw Error("program argument is not valid UTF-8");
        return {0, {}, arg};
    }
    case Op::EnvHas: {
        if (text.empty()) throw Error("environment variable name must not be empty");
        const std::string key(text);
        return {std::getenv(key.c_str()) != nullptr ? 1 : 0, {}};
    }
    case Op::EnvGet: {
        if (text.empty()) throw Error("environment variable name must not be empty");
        const std::string key(text);
        const char* value = std::getenv(key.c_str());
        if (value && !valid_utf8(value)) throw Error("environment variable value is not valid UTF-8");
        return {0, {}, value ? std::string(value) : std::string{}};
    }
    case Op::IoEprintln: {
        std::cerr.write(text.data(), static_cast<std::streamsize>(text.size())).put('\n');
        std::cerr.flush();
        return {};
    }
    case Op::TimeNowUnixMs: {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
        return {0, {}, {}, static_cast<std::int64_t>(ms), true};
    }
    case Op::TimeMonotonicMs: {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
        return {0, {}, {}, static_cast<std::int64_t>(ms), true};
    }
    case Op::MapNew:
        return {0, std::make_unique<StrMapResource>()};
    case Op::MapSet: {
        auto& m = resource<StrMapResource>(objects[0], Kind::StrMap).entries;
        if (m.size() >= StrMapResource::max_entries && !m.contains(std::string(text)))
            throw Error("StrMap capacity exceeded");
        m.insert_or_assign(std::string(text), std::string(extra));
        return {};
    }
    case Op::MapGet: {
        const auto& m = resource<StrMapResource>(objects[0], Kind::StrMap).entries;
        const auto it = m.find(std::string(text));
        return {0, {}, it != m.end() ? it->second : std::string{}};
    }
    case Op::MapHas: {
        const auto& m = resource<StrMapResource>(objects[0], Kind::StrMap).entries;
        return {m.contains(std::string(text)) ? 1 : 0, {}};
    }
    case Op::MapRemove: {
        auto& m = resource<StrMapResource>(objects[0], Kind::StrMap).entries;
        return {m.erase(std::string(text)) > 0 ? 1 : 0, {}};
    }
    case Op::MapLen: {
        const auto& m = resource<StrMapResource>(objects[0], Kind::StrMap).entries;
        return {static_cast<std::int32_t>(m.size()), {}};
    }
    case Op::MapKeys: {
        const auto& m = resource<StrMapResource>(objects[0], Kind::StrMap).entries;
        std::string out;
        bool first = true;
        for (const auto& [k, _] : m) {
            if (!first) out.push_back('\n');
            first = false;
            out += k;
        }
        return {0, {}, std::move(out)};
    }
    case Op::JsonValid: {
        json_impl::Value root;
        json_impl::Parser parser(text);
        return {parser.parse(root) ? 1 : 0, {}};
    }
    case Op::JsonHas: {
        json_impl::Value root;
        json_impl::Parser parser(text);
        if (!parser.parse(root)) return {0, {}};
        return {json_impl::lookup_path(root, extra) != nullptr ? 1 : 0, {}};
    }
    case Op::JsonGetStr: {
        json_impl::Value root;
        json_impl::Parser parser(text);
        if (!parser.parse(root)) throw Error("invalid JSON document");
        const auto* node = json_impl::lookup_path(root, extra);
        if (!node) throw Error("JSON path not found");
        if (node->type != json_impl::Value::Type::String) throw Error("JSON value is not a string");
        return {0, {}, node->str};
    }
    case Op::JsonGetI64: {
        json_impl::Value root;
        json_impl::Parser parser(text);
        if (!parser.parse(root)) throw Error("invalid JSON document");
        const auto* node = json_impl::lookup_path(root, extra);
        if (!node) throw Error("JSON path not found");
        if (node->type != json_impl::Value::Type::Int) throw Error("JSON value is not an integer");
        return {0, {}, {}, node->integer, true};
    }
    case Op::JsonEscape:
        return {0, {}, json_impl::escape_string(text)};
    case Op::JsonIsStr: {
        json_impl::Value root;
        json_impl::Parser parser(text);
        if (!parser.parse(root)) return {0, {}};
        const auto* node = json_impl::lookup_path(root, extra);
        return {(node && node->type == json_impl::Value::Type::String) ? 1 : 0, {}};
    }
    case Op::JsonIsI64: {
        json_impl::Value root;
        json_impl::Parser parser(text);
        if (!parser.parse(root)) return {0, {}};
        const auto* node = json_impl::lookup_path(root, extra);
        return {(node && node->type == json_impl::Value::Type::Int) ? 1 : 0, {}};
    }
    case Op::JsonArrayLen: {
        json_impl::Value root;
        json_impl::Parser parser(text);
        if (!parser.parse(root)) return {0, {}};
        const auto* node = extra.empty() ? &root : json_impl::lookup_path(root, extra);
        if (!node || node->type != json_impl::Value::Type::Array) return {0, {}};
        return {static_cast<std::int32_t>(node->arr.size()), {}};
    }
    case Op::JsonGetNumStr: {
        json_impl::Value root;
        json_impl::Parser parser(text);
        if (!parser.parse(root)) return {0, {}, std::string()};
        const auto* node = json_impl::lookup_path(root, extra);
        if (!node) return {0, {}, std::string()};
        if (node->type == json_impl::Value::Type::Int) return {0, {}, std::to_string(node->integer)};
        if (node->type == json_impl::Value::Type::Float) return {0, {}, node->str};
        return {0, {}, std::string()};
    }
#ifndef _WIN32
    case Op::Listen: return {0, listen(ints[0])};
    case Op::ListenAddr: return {0, listen_addr(text, ints[1])};
    case Op::Port: return {resource<Socket>(objects[0], Kind::Listener).port, {}};
    case Op::Accept: return {0, accept(resource<Socket>(objects[0], Kind::Listener), ints[1])};
    case Op::Connect:
    case Op::TryConnect:
        return {0, connect(ints[0], ints[1], op == Op::TryConnect)};
    case Op::ConnectAddr:
    case Op::TryConnectAddr:
        return {0, connect_addr(text, ints[1], ints[2], op == Op::TryConnectAddr)};
    case Op::ConnectStatus:
        return {resource<Socket>(objects[0], Kind::Stream).connect_status, {}};
    case Op::Read: return {read(resource<Socket>(objects[0], Kind::Stream),
                                resource<Buffer>(objects[1], Kind::Bytes), ints[2], ints[3]), {}};
    case Op::Write: return {write(resource<Socket>(objects[0], Kind::Stream),
                                  resource<Buffer>(objects[1], Kind::Bytes), ints[2]), {}};
    case Op::FileRead: return {read_file(text, resource<Buffer>(objects[1], Kind::Bytes)), {}};
    case Op::FilePublishNew: return {publish_file(text, resource<Buffer>(objects[1], Kind::Bytes)), {}};
    case Op::FileWrite: return {write_file_atomic(text, resource<Buffer>(objects[1], Kind::Bytes)), {}};
    case Op::FileAppend: return {append_file(text, resource<Buffer>(objects[1], Kind::Bytes)), {}};
    case Op::FileExists: return {file_exists(text), {}};
    case Op::FileSize: return {0, {}, {}, file_size(text), true};
    case Op::FileRemove: return {remove_file(text), {}};
    case Op::FsMkdirAll: return {mkdir_all(text), {}};
    case Op::FsListDir: return {0, {}, list_dir(text)};
    case Op::TermIsTty:
        return {isatty(STDIN_FILENO) && isatty(STDOUT_FILENO) ? 1 : 0, {}};
    case Op::TermOpen:
        return {0, open_terminal()};
    case Op::TermCols:
        return {resource<TerminalSession>(objects[0], Kind::Terminal).cols(), {}};
    case Op::TermRows:
        return {resource<TerminalSession>(objects[0], Kind::Terminal).rows(), {}};
    case Op::TermWrite:
        return {resource<TerminalSession>(objects[0], Kind::Terminal)
                    .write_buffer(resource<Buffer>(objects[1], Kind::Bytes)), {}};
    case Op::TermReadEvent:
        return {resource<TerminalSession>(objects[0], Kind::Terminal).read_event(ints[1]), {}};
#else
    default: throw Error("loopback TCP and terminal I/O are supported on macOS and Linux");
#endif
    }
    throw std::logic_error("unknown binary I/O operation");
}

std::unique_ptr<AsyncOp> start_async(Op op, const Scalars& ints, const Resources& objects,
                                     std::string_view text, std::string_view extra) {
#ifndef _WIN32
    (void)extra;
    switch (op) {
    case Op::Accept:
        return std::make_unique<AcceptAsyncOp>(resource<Socket>(objects[0], Kind::Listener), ints[1]);
    case Op::Connect:
    case Op::TryConnect:
        return std::make_unique<ConnectAsyncOp>(ints[0], ints[1], op == Op::TryConnect);
    case Op::ConnectAddr:
    case Op::TryConnectAddr:
        return std::make_unique<ConnectAddrAsyncOp>(text, ints[1], ints[2], op == Op::TryConnectAddr);
    case Op::Read:
        return std::make_unique<ReadAsyncOp>(
            resource<Socket>(objects[0], Kind::Stream), resource<Buffer>(objects[1], Kind::Bytes), ints[2], ints[3]);
    case Op::Write:
        return std::make_unique<WriteAsyncOp>(
            resource<Socket>(objects[0], Kind::Stream), resource<Buffer>(objects[1], Kind::Bytes), ints[2]);
    default:
        throw std::logic_error("operation is not an async socket op");
    }
#else
    (void)op;
    (void)ints;
    (void)objects;
    (void)text;
    (void)extra;
    throw Error("loopback TCP and terminal I/O are supported on macOS and Linux");
#endif
}

std::optional<bool> json_get_bool(std::string_view text, std::string_view path) {
    json_impl::Value root;
    json_impl::Parser parser(text);
    if (!parser.parse(root)) return std::nullopt;
    const auto* node = json_impl::lookup_path(root, path);
    if (!node || node->type != json_impl::Value::Type::Bool) return std::nullopt;
    return node->boolean;
}

std::optional<std::string> json_get_string(std::string_view text, std::string_view path) {
    json_impl::Value root;
    json_impl::Parser parser(text);
    if (!parser.parse(root)) return std::nullopt;
    const auto* node = json_impl::lookup_path(root, path);
    if (!node || node->type != json_impl::Value::Type::String) return std::nullopt;
    return node->str;
}

std::optional<std::int64_t> json_get_int(std::string_view text, std::string_view path) {
    json_impl::Value root;
    json_impl::Parser parser(text);
    if (!parser.parse(root)) return std::nullopt;
    const auto* node = json_impl::lookup_path(root, path);
    if (!node || node->type != json_impl::Value::Type::Int) return std::nullopt;
    return node->integer;
}

std::optional<std::size_t> json_array_len(std::string_view text, std::string_view path) {
    json_impl::Value root;
    json_impl::Parser parser(text);
    if (!parser.parse(root)) return std::nullopt;
    const auto* node = path.empty() ? &root : json_impl::lookup_path(root, path);
    if (!node || node->type != json_impl::Value::Type::Array) return std::nullopt;
    return node->arr.size();
}

std::optional<std::vector<std::string>> json_object_keys(std::string_view text, std::string_view path) {
    json_impl::Value root;
    json_impl::Parser parser(text);
    if (!parser.parse(root)) return std::nullopt;
    const auto* node = path.empty() ? &root : json_impl::lookup_path(root, path);
    if (!node || node->type != json_impl::Value::Type::Object) return std::nullopt;
    std::vector<std::string> keys;
    keys.reserve(node->obj.size());
    for (const auto& [k, _] : node->obj) keys.push_back(k);
    return keys;
}

bool extract_and_wipe_bytes(Resource* resource, std::vector<std::uint8_t>& out) {
    out.clear();
    if (!resource || resource->kind != Kind::Bytes) return false;
    auto* buf = static_cast<Buffer*>(resource);
    out.assign(buf->data.begin(), buf->data.end());
    if (!buf->data.empty()) {
        volatile std::uint8_t* p = buf->data.data();
        for (std::size_t i = 0; i < buf->data.size(); ++i) p[i] = 0;
        std::atomic_signal_fence(std::memory_order_seq_cst);
        buf->data.clear();
    }
    return true;
}

} // namespace salus::live_io
