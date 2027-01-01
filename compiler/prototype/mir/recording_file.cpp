#include "recording.hpp"
#include "replay_fingerprint.hpp"
#include "third_party/monocypher/monocypher.h"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <utility>
#ifndef _WIN32
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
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

// 열린 저장소 자체를 잠가 별칭도 같은 잠금을 사용하게 한다. 프로세스가 끝나면 잠금이 풀린다.
void lock_store(int directory, int mode) {
    while (flock(directory, mode | LOCK_NB) < 0) {
        if (errno == EINTR) continue;
        if (errno == EWOULDBLOCK || errno == EAGAIN)
            throw RecordError("source store is busy; retry after recording or pruning finishes");
        throw RecordError("cannot lock the source store directory");
    }
}

FileIdentity identity_of(const struct stat& st) {
    return {static_cast<std::uintmax_t>(st.st_dev), static_cast<std::uintmax_t>(st.st_ino)};
}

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
void key_bytes(Key& key, bool create, FileIdentity* identity = nullptr) {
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
    if (identity) *identity = identity_of(st);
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

static void save_recording_with_key(const fs::path& path, const Recording& recording, const Key& key) {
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
    crypto_aead_lock(mac + mac_size, mac, key.data(), nonce, data(header), header.size(),
                     data(payload), payload.size());
    crypto_wipe(payload.data(), payload.size());
    if (!publish(path, file.data(), file.size())) throw RecordError("recording already exists; choose a new filename");
}

void save_recording(const fs::path& path, const Recording& recording) {
    LocalKey key;
    key_bytes(key.bytes, false);
    save_recording_with_key(path, recording, key.bytes);
}

Recording load_recording(const fs::path& path, RecordingFiles* files) {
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
    if (files) files->recording = identity_of(st);
    key_bytes(key.bytes, false, files ? &files->key : nullptr);
    const auto* nonce = data(file) + header_size;
    const auto* mac = nonce + nonce_size;
    std::string payload(file.size() - overhead, '\0');
    if (crypto_aead_unlock(data(payload), mac, key.bytes.data(), nonce, data(header), header.size(),
                           mac + mac_size, payload.size()) != 0) throw RecordError("recording authentication failed");
    return decode_recording(payload, version);
}

namespace {
// 열린 정규 파일의 바이트 전체다. 정규 파일이 아니거나 읽지 못하면 nullopt다.
std::optional<std::string> regular_bytes(int fd, struct stat& st) {
    if (fd < 0 || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) return std::nullopt;
    std::string bytes;
    char buffer[4096];
    for (;;) {
        const auto n = read(fd, buffer, sizeof buffer);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return std::nullopt;
        if (n == 0) return bytes;
        bytes.append(buffer, static_cast<std::size_t>(n));
    }
}

std::optional<std::string> regular_bytes(int fd) {
    struct stat st{};
    return regular_bytes(fd, st);
}

std::optional<std::string> regular_file_at(int directory, const fs::path& path) {
    Descriptor in(openat(directory, path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    return regular_bytes(in.fd);
}

// 원문 저장소 디렉터리(directory) 안에 name으로 게시한다. publish와 같이 비공개 임시 파일에 쓰고 디스크에 내린 뒤 덮어쓰지
// 않는 링크로 공개하되, 모든 이름을 열어 둔 디렉터리 기준으로 푼다. mkstemp는 디렉터리 디스크립터를 받지 않으므로 임시
// 이름(".salus-src-" 뒤 무작위 16진 16자리)을 직접 고르고 O_EXCL로 만든다.
bool publish_at(int directory, const std::string& name, const void* data, std::size_t size,
                std::string_view prefix = ".salus-src-") {
    std::string temp;
    int fd = -1;
    for (int attempt = 0; fd < 0 && attempt < 16; ++attempt) {
        std::array<Byte, 8> noise{};
        random_bytes(noise.data(), noise.size());
        temp = prefix;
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

namespace {
constexpr char auth_marker[] = ".salus-source-auth";
constexpr std::string_view marker_magic = "SALSAU01", blob_magic = "SALSB001";
constexpr std::string_view key_domain = "salus-source-auth-key-v1";
constexpr std::string_view init_prefix = ".salus-auth-init-";
constexpr std::size_t tag_size = 32;
}

// 원문용 키는 기록 키에서 별도 도메인으로 파생한다. 태그는 저장소 ID와 파일 종류를
// 묶고, 원문 항목에는 파일 이름으로 쓰는 내용 해시도 묶는다. 내용은 암호화하지 않는다.
struct SourceAuthentication {
    LocalKey recording_key;
    LocalKey store_key;
    std::string id;

    explicit SourceAuthentication(bool create) {
        key_bytes(recording_key.bytes, create);
        crypto_blake2b_keyed(store_key.bytes.data(), store_key.bytes.size(), recording_key.bytes.data(),
                            recording_key.bytes.size(), data(key_domain), key_domain.size());
    }

    Key tag(std::string_view magic, std::string_view digest = {}) const {
        const std::string message = std::string(magic) + id + std::string(digest);
        Key result;
        crypto_blake2b_keyed(result.data(), result.size(), store_key.bytes.data(), store_key.bytes.size(),
                            data(std::string_view(message)), message.size());
        return result;
    }

    std::string encode(std::string_view raw, std::string_view digest) const {
        const auto mac = tag(blob_magic, digest);
        std::string blob(blob_magic);
        blob.append(reinterpret_cast<const char*>(mac.data()), mac.size());
        blob.append(raw);
        return blob;
    }

    bool valid_blob(std::string_view blob, std::string_view digest) const {
        if (blob.size() < blob_magic.size() + tag_size || !blob.starts_with(blob_magic)) return false;
        const auto expected = tag(blob_magic, digest);
        return crypto_verify32(expected.data(), data(blob.substr(blob_magic.size(), tag_size))) == 0 &&
               source_digest(blob.substr(blob_magic.size() + tag_size)) == digest;
    }
};

namespace {
std::optional<std::string> auth_marker_bytes(int directory) {
    Descriptor fd(openat(directory, auth_marker, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (fd.fd < 0 && errno == ENOENT) return std::nullopt;
    struct stat st{};
    constexpr auto size = marker_magic.size() + source_store_id_size + tag_size;
    if (fd.fd < 0 || fstat(fd.fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size != static_cast<off_t>(size))
        throw RecordError("invalid source store authentication marker");
    std::string marker(size, '\0');
    read_exactly(fd.fd, marker.data(), marker.size(), "cannot read source store authentication marker");
    if (!marker.starts_with(marker_magic)) throw RecordError("invalid source store authentication marker");
    return marker;
}

void verify_marker(const SourceAuthentication& auth, std::string_view marker) {
    const auto pin = marker.substr(marker_magic.size(), source_store_id_size);
    const auto expected = auth.tag(marker_magic);
    if (pin != auth.id || crypto_verify32(expected.data(), data(marker.substr(marker_magic.size() + source_store_id_size))) != 0)
        throw RecordError("source store authentication failed");
}

std::shared_ptr<SourceAuthentication> read_auth(int directory, bool required,
                                                const std::optional<std::string>& expected = {}) {
    const auto marker = auth_marker_bytes(directory);
    if (!marker) {
        if (required || expected) throw RecordError("authenticated source store marker is missing");
        return {};
    }
    auto auth = std::make_shared<SourceAuthentication>(false);
    auth->id = marker->substr(marker_magic.size(), source_store_id_size);
    verify_marker(*auth, *marker);
    if (expected && *expected != auth->id) throw RecordError("source store does not match the recording");
    return auth;
}

bool empty_for_auth(int directory) {
    const int copy = fcntl(directory, F_DUPFD_CLOEXEC, 0);
    DIR* listing = copy < 0 ? nullptr : fdopendir(copy);
    if (!listing) {
        if (copy >= 0) close(copy);
        throw RecordError("cannot read the source store directory");
    }
    rewinddir(listing);
    bool empty = true;
    for (;;) {
        errno = 0;
        const dirent* item = readdir(listing);
        if (!item) break;
        const std::string_view name(item->d_name);
        if (name == "." || name == "..") continue;
        // 초기화 도중 끊기면 전용 임시 파일이 남을 수 있다.
        if (name.starts_with(init_prefix) && name.size() == init_prefix.size() + 16 &&
            std::ranges::all_of(name.substr(init_prefix.size()), [](char c) {
                return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
            })) continue;
        empty = false;
        break;
    }
    const bool failed = errno != 0;
    closedir(listing);
    if (failed) throw RecordError("cannot read the source store directory");
    return empty;
}

// 인증 표식이 없을 때에만 전용 잠금으로 바꾼다. 잠금을 바꾸는 동안 다른 기록기가
// 초기화했을 수 있으므로 표식을 다시 읽은 뒤, 필요한 경우에만 빈 저장소에 게시한다.
std::shared_ptr<SourceAuthentication> writer_auth(int directory, bool authenticate) {
    if (auto current = read_auth(directory, false)) return current;
    if (!authenticate) return {};
    lock_store(directory, LOCK_EX);
    auto auth = read_auth(directory, false);
    if (!auth) {
        if (!empty_for_auth(directory)) throw RecordError("authenticated source stores must be initialized in an empty directory");
        auth = std::make_shared<SourceAuthentication>(true);
        auth->id.resize(source_store_id_size);
        random_bytes(auth->id.data(), auth->id.size());
        const auto mac = auth->tag(marker_magic);
        std::string marker = std::string(marker_magic) + auth->id;
        marker.append(reinterpret_cast<const char*>(mac.data()), mac.size());
        if (!publish_at(directory, auth_marker, marker.data(), marker.size(), init_prefix))
            throw RecordError("cannot initialize source store authentication");
        if (fsync(directory) < 0) throw RecordError("cannot flush the authenticated source store directory");
    }
    lock_store(directory, LOCK_SH);
    return auth;
}

std::optional<std::string> read_authenticated(int directory, const SourceAuthentication& auth,
                                               const std::string& digest) {
    Descriptor fd(openat(directory, digest.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    if (fd.fd < 0 && errno == ENOENT) return std::nullopt;
    auto blob = regular_bytes(fd.fd);
    if (!blob || !auth.valid_blob(*blob, digest))
        throw RecordError("source store object authentication failed");
    blob->erase(0, blob_magic.size() + tag_size);
    return blob;
}

// 첫 판과 모든 교체 판의 필요 원문을 인증한 뒤에만, 기록에 저장소 ID를 넣어 게시한다.
// 일부 원문만 남은 상태에서 만들어진 기록을 완전한 인증 기록으로 보이지 않게 한다.
void save_authenticated(int directory, const SourceAuthentication& auth, const fs::path& path, Recording& recording) {
    const auto marker = auth_marker_bytes(directory);
    if (!marker) throw RecordError("authenticated source store marker is missing");
    verify_marker(auth, *marker);
    const auto needed = needed_sources(recording);
    if (!needed) throw RecordError("cannot verify the recording's source revisions");
    for (const auto& digest : *needed)
        if (!read_authenticated(directory, auth, digest))
            throw RecordError("cannot save authenticated recording: source store object is missing");
    recording.source_store_id = auth.id;
    save_recording_with_key(path, recording, auth.recording_key.bytes);
}
} // namespace

std::optional<std::string> regular_file(const fs::path& path) {
    return regular_file_at(AT_FDCWD, path);
}

SourceStore::SourceStore(const fs::path& directory, bool authenticate) {
    // 끝의 '/'는 떼고 연다(경로가 '/'뿐이면 그대로). 끝에 '/'가 붙은 이름은 마지막 이름이 심볼릭 링크여도 그 대상
    // 디렉터리를 가리키므로(O_NOFOLLOW가 막지 못한다), 떼어야 링크 거부가 표기와 상관없이 성립한다.
    std::string name = directory.string();
    while (name.size() > 1 && name.back() == '/') name.pop_back();
    const auto open_directory = [&] { return open(name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC); };
    Descriptor held(open_directory());
    bool created = false;
    if (held.fd < 0 && errno == ENOENT) {
        created = mkdir(name.c_str(), 0700) == 0;
        if (!created && errno != EEXIST)
            throw RecordError("cannot create the --keep-sources directory");
        held.fd = open_directory();
    }
    // 마지막 이름이 심볼릭 링크면 O_NOFOLLOW가 ELOOP로, 디렉터리가 아니면 O_DIRECTORY가 ENOTDIR로 거부한다.
    if (held.fd < 0 && (errno == ELOOP || errno == ENOTDIR))
        throw RecordError("--keep-sources must name a directory that is not a symbolic link");
    struct stat st{};
    if (held.fd < 0 || fstat(held.fd, &st) < 0 || !S_ISDIR(st.st_mode) || faccessat(held.fd, ".", W_OK | X_OK, 0) < 0)
        throw RecordError("cannot write in the --keep-sources directory");
    lock_store(held.fd, LOCK_SH);
    authentication_ = writer_auth(held.fd, authenticate);
    if (created && authentication_) {
        auto parent = fs::path(name).parent_path();
        if (parent.empty()) parent = ".";
        Descriptor parent_fd(open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
        if (parent_fd.fd < 0 || fsync(parent_fd.fd) < 0)
            throw RecordError("cannot flush the authenticated source store's parent directory");
    }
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
        return existing && (authentication_ ? authentication_->valid_blob(*existing, name) : source_digest(*existing) == name);
    };
    try {
        if (same()) return;
        std::string sealed;
        if (authentication_) {
            sealed = authentication_->encode(bytes, name);
            bytes = sealed;
        }
        if (publish_at(directory_, name, bytes.data(), bytes.size()) || same()) return;
    } catch (const RecordError&) {
    }
    throw RecordError("cannot keep a source in the --keep-sources directory");
}

void SourceStore::save(const fs::path& path, Recording& recording) const {
    if (authentication_) {
        if (fsync(directory_) < 0) throw RecordError("cannot flush the authenticated source store directory");
        save_authenticated(directory_, *authentication_, path, recording);
    }
    else save_recording(path, recording);
}

SourceReader::SourceReader(const fs::path& directory, bool required, const std::optional<std::string>& expected)
    : path_(directory) {
    Descriptor held(open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
#if defined(O_SEARCH) || defined(O_PATH)
    // 재생에는 이름으로 찾을 권한만 필요하다. 목록을 읽을 수 없어도 이름으로 파일을 찾을 수 있는 저장소는 허용한다.
#ifdef O_SEARCH
    constexpr int search_only = O_SEARCH;
#else
    constexpr int search_only = O_PATH;
#endif
    if (held.fd < 0 && errno == EACCES) held.fd = open(directory.c_str(), search_only | O_DIRECTORY | O_CLOEXEC);
#endif
    if (held.fd < 0) throw RecordError("--sources-from must name a directory");
    authentication_ = read_auth(held.fd, required, expected);
    if (authentication_) {
        directory_ = held.fd;
        held.fd = -1;
    }
}

SourceReader::~SourceReader() {
    if (directory_ >= 0) close(directory_);
}

std::optional<std::string> SourceReader::read(const std::string& digest) const {
    if (!is_digest(digest)) return std::nullopt;
    if (authentication_) return read_authenticated(directory_, *authentication_, digest);
    return regular_file(path_ / digest);
}

// 이어 간 기록도 동일한 인증 저장소를 가리킨다. 보호할 원문 목록의 게시에는
// 공유 잠금이 필요하며, 정리 명령은 배타 잠금으로 이 구간과 겹치지 않게 한다.
void SourceReader::save(const fs::path& path, Recording& recording) const {
    if (!authentication_) throw RecordError("authenticated source store is required");
    lock_store(directory_, LOCK_SH);
    save_authenticated(directory_, *authentication_, path, recording);
}

StoreDirectory::StoreDirectory(const fs::path& directory, std::vector<RecordingFiles> protected_files, bool prune,
                               bool required, const std::optional<std::string>& expected)
    : protected_files_(std::move(protected_files)) {
    // SourceStore와 같이 끝의 '/'를 떼고 연다. 정리 명령은 디렉터리를 만들지 않는다.
    std::string name = directory.string();
    while (name.size() > 1 && name.back() == '/') name.pop_back();
    Descriptor held(open(name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (held.fd < 0 && (errno == ELOOP || errno == ENOTDIR))
        throw RecordError("sources requires a directory that is not a symbolic link");
    struct stat st{};
    if (held.fd < 0 || fstat(held.fd, &st) < 0 || !S_ISDIR(st.st_mode))
        throw RecordError("cannot open the source store directory");
    if (prune) lock_store(held.fd, LOCK_EX);
    authentication_ = read_auth(held.fd, required, expected);
    directory_ = held.fd;
    held.fd = -1;
}

StoreDirectory::~StoreDirectory() {
    if (directory_ >= 0) close(directory_);
}

std::optional<StoreEntry::Kind> StoreDirectory::protected_kind(FileIdentity file) const {
    for (const auto& files : protected_files_) {
        if (file == files.recording) return StoreEntry::Kind::KeptRecording;
        if (file == files.key) return StoreEntry::Kind::RecordingKey;
    }
    return std::nullopt;
}

StoreEntry::Kind StoreDirectory::classify(const std::string& name) const {
    // 종류를 링크를 따르지 않고 먼저 본다. 이름이 해시 형식인 정규 파일만 열어 내용을 확인한다.
    struct stat st{};
    if (fstatat(directory_, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) return StoreEntry::Kind::Unreadable;
    if (const auto kind = protected_kind(identity_of(st))) return *kind;
    if (authentication_ && name == auth_marker) return StoreEntry::Kind::AuthenticationMarker;
    if (S_ISLNK(st.st_mode)) return StoreEntry::Kind::Link;
    if (S_ISDIR(st.st_mode)) return StoreEntry::Kind::Directory;
    if (!S_ISREG(st.st_mode)) return StoreEntry::Kind::Special;
    if (!is_digest(name)) return StoreEntry::Kind::Name;
    Descriptor in(openat(directory_, name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    const auto bytes = regular_bytes(in.fd, st);
    if (!bytes) return StoreEntry::Kind::Unreadable;
    if (const auto kind = protected_kind(identity_of(st))) return *kind;
    if (authentication_)
        return authentication_->valid_blob(*bytes, name) ? StoreEntry::Kind::Source : StoreEntry::Kind::Authentication;
    return source_digest(*bytes) == name ? StoreEntry::Kind::Source : StoreEntry::Kind::Content;
}

std::vector<StoreEntry> StoreDirectory::entries() const {
    // 열어 둔 디스크립터의 사본으로 읽는다(closedir이 사본을 닫는다). 경로를 다시 풀지 않는다.
    const int copy = fcntl(directory_, F_DUPFD_CLOEXEC, 0);
    DIR* listing = copy < 0 ? nullptr : fdopendir(copy);
    if (!listing) {
        if (copy >= 0) close(copy);
        throw RecordError("cannot read the source store directory");
    }
    rewinddir(listing);
    std::vector<std::string> names;
    for (;;) {
        errno = 0;
        const dirent* item = readdir(listing);
        if (!item) break;
        const std::string_view name = item->d_name;
        if (name != "." && name != "..") names.emplace_back(name);
    }
    const bool failed = errno != 0;
    closedir(listing);
    if (failed) throw RecordError("cannot read the source store directory");
    std::ranges::sort(names);
    std::vector<StoreEntry> result;
    for (auto& name : names) {
        const auto kind = classify(name);
        result.push_back({std::move(name), kind});
    }
    return result;
}

bool StoreDirectory::has_source(const std::string& digest) const {
    if (!is_digest(digest)) return false;
    if (authentication_) {
        try { return read_authenticated(directory_, *authentication_, digest).has_value(); }
        catch (const RecordError&) { return false; }
    }
    const auto bytes = regular_file_at(directory_, digest);
    return bytes && source_digest(*bytes) == digest;
}

namespace {

int rename_exclusive(int dir, const char* name, const char* temp) {
#if defined(__APPLE__) && defined(RENAME_EXCL)
    return renameatx_np(dir, name, dir, temp, RENAME_EXCL);
#elif defined(__linux__) && defined(RENAME_NOREPLACE)
    return renameat2(dir, name, dir, temp, RENAME_NOREPLACE);
#else
    (void)dir;
    (void)name;
    (void)temp;
    errno = ENOTSUP;
    return -1;
#endif
}

} // namespace

StoreDirectory::Removal StoreDirectory::remove(const std::string& name, std::string& isolated) const {
    // 목적지가 없는 경우에만 옮긴다. 충돌하면 새 무작위 이름으로 다시 시도한다.
    constexpr int max_attempts = 8;
    std::string temp;
    for (int attempt = 1; attempt <= max_attempts; ++attempt) {
        std::array<Byte, 16> noise{};
        try {
            random_bytes(noise.data(), noise.size());
        } catch (const RecordError&) {
            return Removal::Failed;
        }
        temp = ".salus-prune-";
        for (const auto byte : noise) {
            temp += "0123456789abcdef"[byte >> 4];
            temp += "0123456789abcdef"[byte & 15];
        }
        if (rename_exclusive(directory_, name.c_str(), temp.c_str()) == 0) break;
        const int error = errno;
        if (error == ENOTSUP || error == EOPNOTSUPP || error == EINVAL || error == ENOSYS)
            return Removal::Unsupported;
        if (error != EEXIST || attempt == max_attempts) return Removal::Failed;
    }
    const auto still_at_temp = [&](const struct stat& expected) {
        struct stat current{};
        return fstatat(directory_, temp.c_str(), &current, AT_SYMLINK_NOFOLLOW) == 0 &&
               identity_of(expected) == identity_of(current);
    };
    // 원래 이름은 검증과 삭제에 쓰지 않는다. 링크나 FIFO로 바뀌었어도 따르거나 입력을 기다리지 않는다.
    struct stat moved{}, opened{};
    const bool identified = fstatat(directory_, temp.c_str(), &moved, AT_SYMLINK_NOFOLLOW) == 0;
    Descriptor in(openat(directory_, temp.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
    const auto bytes = regular_bytes(in.fd, opened);
    if (identified && bytes && identity_of(moved) == identity_of(opened) &&
        !protected_kind(identity_of(opened)) &&
        (authentication_ ? authentication_->valid_blob(*bytes, name) : source_digest(*bytes) == name) &&
        still_at_temp(opened) && unlinkat(directory_, temp.c_str(), 0) == 0) return Removal::Removed;

    // 링크 자체를 되돌린다. 그 사이 원래 이름이 다시 생겼거나 링크할 수 없으면 임시 이름에 남긴다.
    if (!identified || !still_at_temp(moved) || linkat(directory_, temp.c_str(), directory_, name.c_str(), 0) < 0 ||
        !still_at_temp(moved) || unlinkat(directory_, temp.c_str(), 0) < 0) isolated = std::move(temp);
    return Removal::Failed;
}

std::array<std::uint8_t, 32> recording_pseudonym_key() {
    LocalKey master;
    key_bytes(master.bytes, true);
    std::array<std::uint8_t, 32> subkey{};
    constexpr std::string_view domain = "salus-phi-pseudonym-v1";
    crypto_blake2b_keyed(subkey.data(), subkey.size(), master.bytes.data(), master.bytes.size(),
                         data(domain), domain.size());
    return subkey;
}

#else
SourceStore::SourceStore(const fs::path&, bool) { throw RecordError("recording requires macOS or Linux"); }
SourceStore::~SourceStore() = default;
void SourceStore::keep(std::string_view) const { throw RecordError("recording requires macOS or Linux"); }
void SourceStore::save(const fs::path&, Recording&) const { throw RecordError("recording requires macOS or Linux"); }
SourceReader::SourceReader(const fs::path&, bool, const std::optional<std::string>&) {
    throw RecordError("replay requires macOS or Linux");
}
SourceReader::~SourceReader() = default;
std::optional<std::string> SourceReader::read(const std::string&) const { return std::nullopt; }
void SourceReader::save(const fs::path&, Recording&) const { throw RecordError("recording requires macOS or Linux"); }
std::optional<std::string> regular_file(const fs::path&) { return std::nullopt; }
StoreDirectory::StoreDirectory(const fs::path&, std::vector<RecordingFiles>, bool, bool, const std::optional<std::string>&) {
    throw RecordError("recording requires macOS or Linux");
}
StoreDirectory::~StoreDirectory() = default;
std::vector<StoreEntry> StoreDirectory::entries() const { return {}; }
bool StoreDirectory::has_source(const std::string&) const { return false; }
StoreDirectory::Removal StoreDirectory::remove(const std::string&, std::string&) const { return Removal::Unsupported; }
StoreEntry::Kind StoreDirectory::classify(const std::string&) const { return StoreEntry::Kind::Unreadable; }
void prepare_destination(const fs::path&) { throw RecordError("recording requires macOS or Linux"); }
void prepare_recording(const fs::path& path) { prepare_destination(path); }
void save_recording(const fs::path& path, const Recording&) { prepare_recording(path); }
Recording load_recording(const fs::path&, RecordingFiles*) { throw RecordError("replay requires macOS or Linux"); }
std::array<std::uint8_t, 32> recording_pseudonym_key() { throw RecordError("recording requires macOS or Linux"); }
#endif

namespace {
bool is_ascii_alnum(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

bool is_luhn_valid(std::string_view digits) {
    int sum = 0;
    bool dbl = false;
    for (std::size_t i = digits.size(); i > 0; --i) {
        int d = digits[i - 1] - '0';
        if (dbl) {
            d *= 2;
            if (d > 9) d -= 9;
        }
        sum += d;
        dbl = !dbl;
    }
    return (sum % 10) == 0;
}

char luhn_check_digit(std::string_view prefix) {
    int sum = 0;
    bool dbl = true;
    for (std::size_t i = prefix.size(); i > 0; --i) {
        int d = prefix[i - 1] - '0';
        if (dbl) {
            d *= 2;
            if (d > 9) d -= 9;
        }
        sum += d;
        dbl = !dbl;
    }
    return static_cast<char>('0' + ((10 - (sum % 10)) % 10));
}

std::string pseudonymize_token(std::string_view tok, const std::array<std::uint8_t, 32>& subkey) {
    bool all_digits = true;
    for (char ch : tok) {
        if (ch < '0' || ch > '9') { all_digits = false; break; }
    }
    const bool preserve_luhn = all_digits && tok.size() >= 6 && is_luhn_valid(tok);
    std::string out(tok.size(), '\0');
    for (std::uint8_t attempt = 0; attempt < 8; ++attempt) {
        std::array<std::uint8_t, 32> digest{};
        std::string msg;
        msg.reserve(tok.size() + 4);
        msg.push_back(static_cast<char>(attempt));
        msg.push_back(':');
        msg.append(tok);
        for (std::size_t pos = 0; pos < tok.size(); ++pos) {
            if ((pos & 31u) == 0u) {
                std::string blk = msg;
                blk.push_back(static_cast<char>(pos / 32u));
                crypto_blake2b_keyed(digest.data(), digest.size(), subkey.data(), subkey.size(),
                                     reinterpret_cast<const std::uint8_t*>(blk.data()), blk.size());
            }
            const std::uint8_t b = digest[pos & 31u];
            const char c = tok[pos];
            if (c >= '0' && c <= '9') out[pos] = static_cast<char>('0' + (b % 10u));
            else if (c >= 'A' && c <= 'Z') out[pos] = static_cast<char>('A' + (b % 26u));
            else out[pos] = static_cast<char>('a' + (b % 26u));
        }
        if (preserve_luhn) {
            out.back() = luhn_check_digit(std::string_view(out.data(), out.size() - 1));
        }
        if (out != tok) return out;
    }
    return out;
}
} // namespace

std::string pseudonymize_phi_bytes(std::string_view input, const std::array<std::uint8_t, 32>& subkey) {
    std::string result;
    result.reserve(input.size());
    std::size_t i = 0;
    while (i < input.size()) {
        if (!is_ascii_alnum(static_cast<unsigned char>(input[i]))) {
            result.push_back(input[i++]);
            continue;
        }
        const std::size_t start = i;
        while (i < input.size() && is_ascii_alnum(static_cast<unsigned char>(input[i]))) ++i;
        const std::string_view tok = input.substr(start, i - start);
        if (tok.size() >= 2) result.append(pseudonymize_token(tok, subkey));
        else result.append(tok);
    }
    return result;
}
} // namespace salus::replay
