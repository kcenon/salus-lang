#include "recording.hpp"
#include "replay_fingerprint.hpp"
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

// 버전 표지를 연관 데이터로 인증한다. 다른 모든 메타데이터는 암호화된다.
// 두 판의 머리는 길이가 같다. 각 봉투는 자기 머리를 연관 데이터로 묶으므로 머리만 바꾼 파일은 인증에 실패한다.
constexpr std::string_view header_v1 = "SALREC01", header_v2 = "SALREC02";
constexpr std::size_t header_size = 8;
static_assert(header_v1.size() == header_size && header_v2.size() == header_size);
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

// 완성된 파일을 link(2)로 게시한다. 기존 파일이나 심볼릭 링크는 절대 교체하지 않는다.
// 완성된 임시 파일을 링크로 공개한다. 기존 파일을 덮어쓰지 않으므로 동시에 같은 이름을 선택해도 먼저 완료한 기록을 보존한다.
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

// 사용자 키 파일에서 인증 암호화에 쓸 바이트를 가져온다. 새 기록용 키 생성과 기존 기록을 열 때의 조건을 구별한다.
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
        in.fd = open_key(); // 동시에 실행된 기록기가 자신의 키를 먼저 게시했다.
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

void prepare_destination(const fs::path& path) {
    struct stat st{};
    const auto parent = path.has_parent_path() ? path.parent_path() : fs::path(".");
    if (lstat(path.c_str(), &st) == 0) throw RecordError("recording already exists; choose a new filename");
    if (errno != ENOENT || access(parent.c_str(), W_OK | X_OK) < 0 || !fs::is_directory(parent))
        throw RecordError("cannot write in the recording directory");
}

void prepare_recording(const fs::path& path) {
    prepare_destination(path);
    LocalKey key;
    key_bytes(key.bytes, true);
}

void save_recording(const fs::path& path, const Recording& recording) {
    LocalKey key;
    key_bytes(key.bytes, false);
    auto payload = encode_recording(recording);
    // 단일 소스와 내장 라이브러리만 쓰는 프로그램은 이전 판과 같은 v1 파일을 만든다.
    const auto header = recording.version() == 2 ? header_v2 : header_v1;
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
    const auto overhead = header_size + nonce_size + mac_size;
    if (in.fd < 0 || fstat(in.fd, &st) < 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= static_cast<off_t>(overhead) || st.st_size > static_cast<off_t>(max_record_file))
        throw RecordError("cannot read a valid recording");
    std::string file(static_cast<std::size_t>(st.st_size), '\0');
    read_exactly(in.fd, file.data(), file.size(), "truncated recording");
    char trailing;
    ssize_t extra;
    do { extra = read(in.fd, &trailing, 1); } while (extra < 0 && errno == EINTR);
    const unsigned version = file.starts_with(header_v1) ? 1 : file.starts_with(header_v2) ? 2 : 0;
    if (extra != 0 || !version) throw RecordError("invalid or unsupported recording");
    const auto header = std::string_view(file).substr(0, header_size);
    LocalKey key;
    key_bytes(key.bytes, false);
    const auto* nonce = data(file) + header_size;
    const auto* mac = nonce + nonce_size;
    std::string payload(file.size() - overhead, '\0');
    if (crypto_aead_unlock(data(payload), mac, key.bytes.data(), nonce, data(header), header.size(),
                           mac + mac_size, payload.size()) != 0) throw RecordError("recording authentication failed");
    return decode_recording(payload, version);
}

namespace {
// 열린 정규 파일의 바이트 전체다. 정규 파일이 아니거나 읽지 못하면 nullopt다.
std::optional<std::string> regular_bytes(int fd) {
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) return std::nullopt;
    std::string bytes;
    char buffer[65536];
    for (;;) {
        const auto n = read(fd, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return std::nullopt;
        if (n == 0) return bytes;
        bytes.append(buffer, static_cast<std::size_t>(n));
    }
}

// 원문 저장소 디렉터리(directory) 안에 name으로 게시한다. publish와 같이 비공개 임시 파일에 쓰고 디스크에 내린 뒤 덮어쓰지
// 않는 링크로 공개하되, 모든 이름을 열어 둔 디렉터리 기준으로 푼다. mkstemp는 디렉터리 디스크립터를 받지 않으므로 임시
// 이름(".salus-src-" 뒤 무작위 16진 16자리)을 직접 고르고 O_EXCL로 만든다.
bool publish_at(int directory, const std::string& name, const void* data, std::size_t size) {
    std::string temp;
    int fd = -1;
    for (int attempt = 0; fd < 0 && attempt < 16; ++attempt) {
        std::array<Byte, 8> noise{};
        random_bytes(noise.data(), noise.size());
        temp = ".salus-src-";
        for (const auto byte : noise) {
            temp += "0123456789abcdef"[byte >> 4];
            temp += "0123456789abcdef"[byte & 15];
        }
        fd = openat(directory, temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd < 0 && errno != EEXIST) break;
    }
    Descriptor out(fd);
    if (out.fd < 0) throw RecordError("cannot create a private file in the recording directory");
    struct Remove {
        int directory;
        const std::string& path;
        ~Remove() { unlinkat(directory, path.c_str(), 0); }
    } cleanup{directory, temp};
    if (fchmod(out.fd, 0600) < 0) throw RecordError("cannot write recording data"); // mkstemp와 같이 umask와 상관없이 0600이다.
    auto* p = static_cast<const Byte*>(data);
    while (size) {
        const auto n = write(out.fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) throw RecordError("cannot write recording data");
        p += n;
        size -= static_cast<std::size_t>(n);
    }
    if (fsync(out.fd) < 0) throw RecordError("cannot flush recording data");
    if (linkat(directory, temp.c_str(), directory, name.c_str(), 0) == 0) return true;
    if (errno == EEXIST) return false;
    throw RecordError("cannot publish recording data in this directory");
}
} // namespace

std::optional<std::string> regular_file(const fs::path& path) {
    Descriptor in(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    return regular_bytes(in.fd);
}

SourceStore::SourceStore(const fs::path& directory) {
    // 끝의 '/'는 떼고 연다(경로가 '/'뿐이면 그대로). 끝에 '/'가 붙은 이름은 마지막 이름이 심볼릭 링크여도 그 대상
    // 디렉터리를 가리키므로(O_NOFOLLOW가 막지 못한다), 떼어야 링크 거부가 표기와 상관없이 성립한다.
    std::string name = directory.string();
    while (name.size() > 1 && name.back() == '/') name.pop_back();
    const auto open_directory = [&] { return open(name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC); };
    Descriptor held(open_directory());
    if (held.fd < 0 && errno == ENOENT) {
        if (mkdir(name.c_str(), 0700) < 0 && errno != EEXIST)
            throw RecordError("cannot create the --keep-sources directory");
        held.fd = open_directory();
    }
    // 마지막 이름이 심볼릭 링크면 O_NOFOLLOW가 ELOOP로, 디렉터리가 아니면 O_DIRECTORY가 ENOTDIR로 거부한다.
    if (held.fd < 0 && (errno == ELOOP || errno == ENOTDIR))
        throw RecordError("--keep-sources must name a directory that is not a symbolic link");
    struct stat st{};
    if (held.fd < 0 || fstat(held.fd, &st) < 0 || !S_ISDIR(st.st_mode) || faccessat(held.fd, ".", W_OK | X_OK, 0) < 0)
        throw RecordError("cannot write in the --keep-sources directory");
    directory_ = held.fd;
    held.fd = -1;
}

SourceStore::~SourceStore() {
    if (directory_ >= 0) close(directory_);
}

void SourceStore::keep(std::string_view bytes) const {
    const auto name = source_digest(bytes);
    // 이미 있는 항목은 링크를 따르지 않고 연다. 심볼릭 링크(ELOOP)·특수 파일·다른 내용이면 저장한 것이 아니다.
    const auto same = [&] {
        Descriptor in(openat(directory_, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        const auto existing = regular_bytes(in.fd);
        return existing && source_digest(*existing) == name;
    };
    try {
        if (same() || publish_at(directory_, name, bytes.data(), bytes.size()) || same()) return;
    } catch (const RecordError&) {
    }
    throw RecordError("cannot keep a source in the --keep-sources directory");
}

std::optional<std::string> stored_source(const fs::path& directory, const std::string& digest) {
    if (!is_digest(digest)) return std::nullopt;
    return regular_file(directory / digest);
}

#else
SourceStore::SourceStore(const fs::path&) { throw RecordError("recording requires macOS or Linux"); }
SourceStore::~SourceStore() = default;
void SourceStore::keep(std::string_view) const { throw RecordError("recording requires macOS or Linux"); }
std::optional<std::string> stored_source(const fs::path&, const std::string&) { return std::nullopt; }
std::optional<std::string> regular_file(const fs::path&) { return std::nullopt; }
void prepare_destination(const fs::path&) { throw RecordError("recording requires macOS or Linux"); }
void prepare_recording(const fs::path& path) { prepare_destination(path); }
void save_recording(const fs::path& path, const Recording&) { prepare_recording(path); }
Recording load_recording(const fs::path&) { throw RecordError("replay requires macOS or Linux"); }
#endif
} // namespace salus::replay
