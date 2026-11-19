#include "recording.hpp"
#include "third_party/monocypher/monocypher.h"

#include <array>
#include <cerrno>
#include <cstdlib>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace salus::replay {
namespace fs = std::filesystem;
#ifndef _WIN32
namespace {

// Authenticate the version marker as associated data. All other metadata is encrypted.
constexpr std::string_view header = "SALREC01";
constexpr std::size_t nonce_size = 24, mac_size = 16;
using Key = std::array<std::uint8_t, 32>;
using Byte = std::uint8_t;

struct Descriptor {
    int fd;
    explicit Descriptor(int value) : fd(value) {}
    Descriptor(const Descriptor&) = delete;
    ~Descriptor() { if (fd >= 0) close(fd); }
};

void read_exactly(int fd, void* bytes, std::size_t size, const char* error) {
    auto* p = static_cast<Byte*>(bytes);
    while (size) {
        const auto n = read(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw RecordError(error);
        p += n;
        size -= static_cast<std::size_t>(n);
    }
}

void random_bytes(void* bytes, std::size_t count) {
    Descriptor random(open("/dev/urandom", O_RDONLY | O_CLOEXEC));
    read_exactly(random.fd, bytes, count, "cannot obtain operating-system randomness");
}

// Publish complete files with link(2). An existing file or symlink is never replaced.
bool publish(const fs::path& path, const void* data, std::size_t size) {
    std::string temp = (path.parent_path() / ".salus-rec-XXXXXX").string();
    Descriptor out(mkstemp(temp.data()));
    if (out.fd < 0) throw RecordError("cannot create a private file in the recording directory");
    struct Remove { const std::string& path; ~Remove() { unlink(path.c_str()); } } cleanup{temp};
    auto* p = static_cast<const Byte*>(data);
    while (size) {
        const auto n = write(out.fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw RecordError("cannot write recording data");
        p += n;
        size -= static_cast<std::size_t>(n);
    }
    if (fsync(out.fd) < 0) throw RecordError("cannot flush recording data");
    if (link(temp.c_str(), path.c_str()) == 0) return true;
    if (errno == EEXIST) return false;
    throw RecordError("cannot publish recording data in this directory");
}

fs::path key_directory() {
    if (auto* state = std::getenv("XDG_STATE_HOME"); state && fs::path(state).is_absolute())
        return fs::path(state) / "salus";
    if (auto* home = std::getenv("HOME"); home && fs::path(home).is_absolute())
        return fs::path(home) / ".local/state/salus";
    throw RecordError("cannot locate the recording key directory");
}

void key_bytes(Key& key, bool create) {
    const auto dir = key_directory();
    if (create) {
        std::error_code error;
        fs::create_directories(dir.parent_path(), error);
        if (error || (mkdir(dir.c_str(), 0700) < 0 && errno != EEXIST))
            throw RecordError("cannot create the private recording key directory");
    }
    struct stat st{};
    if (lstat(dir.c_str(), &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 077))
        throw RecordError("a private recording key directory owned by this user is required");
    const auto path = dir / "record.key";
    auto open_key = [&] { return open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC); };
    Descriptor in(open_key());
    if (in.fd < 0 && create && errno == ENOENT) {
        random_bytes(key.data(), key.size());
        if (publish(path, key.data(), key.size())) return;
        in.fd = open_key(); // A concurrent recorder published its key first.
    }
    if (in.fd < 0 || fstat(in.fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
        (st.st_mode & 077) || st.st_size != static_cast<off_t>(key.size()))
        throw RecordError("recording key unavailable or permissions are unsafe");
    read_exactly(in.fd, key.data(), key.size(), "cannot read the recording key");
}

struct LocalKey {
    Key bytes{};
    ~LocalKey() { crypto_wipe(bytes.data(), bytes.size()); }
};
const Byte* data(std::string_view s) { return reinterpret_cast<const Byte*>(s.data()); }
Byte* data(std::string& s) { return reinterpret_cast<Byte*>(s.data()); }

} // namespace

void prepare_recording(const fs::path& path) {
    struct stat st{};
    const auto parent = path.has_parent_path() ? path.parent_path() : fs::path(".");
    if (lstat(path.c_str(), &st) == 0) throw RecordError("recording already exists; choose a new filename");
    if (errno != ENOENT || access(parent.c_str(), W_OK | X_OK) < 0 || !fs::is_directory(parent))
        throw RecordError("cannot write in the recording directory");
    LocalKey key;
    key_bytes(key.bytes, true);
}

void save_recording(const fs::path& path, const Recording& recording) {
    LocalKey key;
    key_bytes(key.bytes, false);
    auto payload = encode_recording(recording);
    std::string file(header);
    if (header.size() + nonce_size + mac_size + payload.size() > max_record_file)
        throw RecordError("recording exceeds the file size limit");
    file.resize(header.size() + nonce_size + mac_size + payload.size());
    auto* nonce = data(file) + header.size();
    auto* mac = nonce + nonce_size;
    random_bytes(nonce, nonce_size);
    crypto_aead_lock(mac + mac_size, mac, key.bytes.data(), nonce, data(header), header.size(),
                     data(payload), payload.size());
    crypto_wipe(payload.data(), payload.size());
    if (!publish(path, file.data(), file.size())) throw RecordError("recording already exists; choose a new filename");
}

Recording load_recording(const fs::path& path) {
    Descriptor in(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    struct stat st{};
    const auto overhead = header.size() + nonce_size + mac_size;
    if (in.fd < 0 || fstat(in.fd, &st) < 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= static_cast<off_t>(overhead) || st.st_size > static_cast<off_t>(max_record_file))
        throw RecordError("cannot read a valid recording");
    std::string file(static_cast<std::size_t>(st.st_size), '\0');
    read_exactly(in.fd, file.data(), file.size(), "truncated recording");
    char trailing;
    ssize_t extra;
    do { extra = read(in.fd, &trailing, 1); } while (extra < 0 && errno == EINTR);
    if (extra != 0 || !file.starts_with(header)) throw RecordError("invalid or unsupported recording");
    LocalKey key;
    key_bytes(key.bytes, false);
    const auto* nonce = data(file) + header.size();
    const auto* mac = nonce + nonce_size;
    std::string payload(file.size() - overhead, '\0');
    if (crypto_aead_unlock(data(payload), mac, key.bytes.data(), nonce, data(header), header.size(),
                           mac + mac_size, payload.size()) != 0) throw RecordError("recording authentication failed");
    return decode_recording(payload);
}

#else
void prepare_recording(const fs::path&) { throw RecordError("recording requires macOS or Linux"); }
void save_recording(const fs::path& path, const Recording&) { prepare_recording(path); }
Recording load_recording(const fs::path&) { throw RecordError("replay requires macOS or Linux"); }
#endif
} // namespace salus::replay
