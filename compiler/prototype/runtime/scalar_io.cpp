#include "scalar_io.hpp"
#include "syntax.hpp"
#include "../../../runtime/abi/salus_rt_sha256.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cerrno>
#include <cfenv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <istream>
#include <limits>
#include <locale>
#include <locale.h>
#include <mutex>
#include <sstream>
#include <utility>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <xlocale.h>
#endif

namespace salus {

void report_entry_outcome(EntryOutcome result, std::ostream& audit, std::ostream* trace) {
    if (result.status() != 0) {
        audit << "salus: [E_MAIN_ERR] main returned Err\n";
        audit.flush();
    }
    if (!trace) return;
    switch (result.kind) {
    case EntryKind::Unit: *trace << "result unit\n"; break;
    case EntryKind::I32: *trace << "result i32:" << result.value << '\n'; break;
    case EntryKind::Checked: *trace << "result Result<void>:" << (result.value == 0 ? "ok\n" : "err\n"); break;
    }
    trace->flush();
}

// 크기를 서식화한다. 정확한 정수는 소수부 없이, 그 밖에는 왕복 변환이 보장되는
// 가장 짧은 일반형 표현으로 나타낸다. 로캘과 무관하다.
template<class Float>
std::string format_floating(Float value) {
    if (std::isnan(value)) {
        return "nan"; // 모든 부호·페이로드 NaN을 단일 표기로 정규화한다 [CL-69].
    }
    if (std::isinf(value)) {
        return std::signbit(value) ? "-inf" : "inf";
    }
    if (value == 0.0) {
        return "0"; // 음의 영(예: flip_xy에서 생긴 것)도 정규화한다.
    }
    if (std::fabs(value) < 1e15 && std::trunc(value) == value) {
        std::ostringstream os;
        os.imbue(std::locale::classic());
        os << std::fixed << std::setprecision(0) << value;
        return os.str();
    }
    std::string candidate;
    for (int precision = 1; precision <= std::numeric_limits<Float>::max_digits10; ++precision) {
        std::ostringstream os;
        os.imbue(std::locale::classic());
        os << std::setprecision(precision) << value;
        candidate = os.str();
        std::istringstream in(candidate);
        in.imbue(std::locale::classic());
        Float back = 0;
        in >> back;
        // libc++는 올바른 비정규 수를 읽었어도 언더플로에서 failbit를 설정한다.
        // 최대 유한값으로 고정될 수 있는 오버플로를 위해 실패 검사를 유지한다.
        if (back == value && (!in.fail() || std::fpclassify(back) == FP_SUBNORMAL)) {
            break;
        }
    }
    return candidate;
}

std::string format_number(double value) { return format_floating(value); }
std::string format_float32(float value) { return format_floating(value); }

std::string format_point(std::string_view type_name, const std::array<double, 3>& mm) {
    return std::string(type_name) + "(" + format_number(mm[0]) + " mm, " +
           format_number(mm[1]) + " mm, " + format_number(mm[2]) + " mm)";
}

std::string audit_line(std::string_view label) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string line = "audit:";
    for (std::size_t i = 0; i < label.size(); ++i) {
        const auto rest = label.substr(i);
        if (rest.starts_with("\xc2\x85")) { // 유니코드 NEXT LINE이다.
            line += "\\u0085";
            ++i;
            continue;
        }
        if (rest.starts_with("\xe2\x80\xa8") || rest.starts_with("\xe2\x80\xa9")) {
            line += rest[2] == '\xa8' ? "\\u2028" : "\\u2029";
            i += 2;
            continue;
        }
        const char c = label[i];
        const auto byte = static_cast<unsigned char>(c);
        if (c == '\\') {
            line += "\\\\";
        } else if (byte < 0x20 || byte == 0x7f) {
            line += "\\u00";
            line += hex[byte >> 4];
            line += hex[byte & 0xf];
        } else {
            line += c;
        }
    }
    line += '\n';
    return line;
}

namespace {

std::atomic<bool> g_release_audit_required{false};

std::mutex& audit_sink_mutex() {
    static std::mutex* mu = new std::mutex();
    return *mu;
}

std::string sha256_hex_string(std::string_view data) {
    std::array<std::uint8_t, 32> digest{};
    char hex[65]{};
    salus_sha256_oneshot(reinterpret_cast<const std::uint8_t*>(data.data()), data.size(), digest.data());
    salus_sha256_to_hex(digest.data(), digest.size(), hex);
    return std::string(hex, 64);
}

void append_json_escaped(std::string& out, std::string_view text) {
    static constexpr char kHex[] = "0123456789abcdef";
    for (const char ch : text) {
        const auto byte = static_cast<unsigned char>(ch);
        if (ch == '\\') {
            out += "\\\\";
        } else if (ch == '"') {
            out += "\\\"";
        } else if (byte < 0x20u || byte == 0x7fu) {
            out += "\\u00";
            out.push_back(kHex[byte >> 4]);
            out.push_back(kHex[byte & 0x0fu]);
        } else {
            out.push_back(ch);
        }
    }
}

bool is_lower_hex_64(std::string_view sv) {
    if (sv.size() != 64u) return false;
    return std::ranges::all_of(sv, [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

#if !defined(_WIN32)
bool read_fd_all(int fd, std::string& out, std::string& err) {
    if (::lseek(fd, 0, SEEK_SET) == -1) {
        err = std::string("failed to seek SALUS_AUDIT_LOG: ") + std::strerror(errno);
        return false;
    }
    std::array<char, 512> buf{};
    for (;;) {
        const ssize_t n = ::read(fd, buf.data(), buf.size());
        if (n > 0) {
            out.append(buf.data(), static_cast<std::size_t>(n));
        } else if (n == 0) {
            return true;
        } else if (errno != EINTR) {
            err = std::string("failed to read SALUS_AUDIT_LOG: ") + std::strerror(errno);
            return false;
        }
    }
}

bool verify_audit_chain(std::string_view content, std::uint64_t& next_seq, std::string& prev_hex,
                        std::string& err) {
    std::uint64_t expected_seq = 1;
    std::string expected_prev(64, '0');
    std::size_t pos = 0;
    while (pos < content.size()) {
        const std::size_t nl = content.find('\n', pos);
        if (nl == std::string_view::npos) {
            err = "SALUS_AUDIT_LOG hash chain verification failed: truncated trailing record";
            return false;
        }
        const std::string_view line = content.substr(pos, nl - pos);
        constexpr std::string_view kHashPrefix = ",\"hash\":\"";
        constexpr std::string_view kHashSuffix = "\"}";
        constexpr std::size_t kTailLen = kHashPrefix.size() + 64u + kHashSuffix.size();
        if (line.size() <= kTailLen || !line.ends_with(kHashSuffix) ||
            line.substr(line.size() - kTailLen, kHashPrefix.size()) != kHashPrefix) {
            err = "SALUS_AUDIT_LOG hash chain verification failed: malformed record format";
            return false;
        }
        const std::string_view stored_hash = line.substr(line.size() - 66u, 64u);
        if (!is_lower_hex_64(stored_hash)) {
            err = "SALUS_AUDIT_LOG hash chain verification failed: malformed record digest";
            return false;
        }
        std::string core(line.substr(0, line.size() - kTailLen));
        core.push_back('}');
        const std::string seq_prefix = "{\"seq\":" + std::to_string(expected_seq) + ",";
        const std::string prev_suffix = ",\"prev\":\"" + expected_prev + "\"}";
        if (!core.starts_with(seq_prefix) || !core.ends_with(prev_suffix)) {
            err = "SALUS_AUDIT_LOG hash chain verification failed: broken chain at seq " +
                  std::to_string(expected_seq);
            return false;
        }
        const std::string computed = sha256_hex_string(core);
        if (computed != stored_hash) {
            err = "SALUS_AUDIT_LOG hash chain verification failed: SHA-256 mismatch at seq " +
                  std::to_string(expected_seq);
            return false;
        }
        expected_prev = computed;
        ++expected_seq;
        pos = nl + 1;
    }
    next_seq = expected_seq;
    prev_hex = std::move(expected_prev);
    return true;
}

bool write_fd_all(int fd, std::string_view data, std::string& err) {
    std::size_t offset = 0;
    while (offset < data.size()) {
        const ssize_t n = ::write(fd, data.data() + offset, data.size() - offset);
        if (n > 0) {
            offset += static_cast<std::size_t>(n);
        } else if (n == 0) {
            err = "failed to write SALUS_AUDIT_LOG: zero-byte write";
            return false;
        } else if (errno != EINTR) {
            err = std::string("failed to write SALUS_AUDIT_LOG: ") + std::strerror(errno);
            return false;
        }
    }
    while (::fsync(fd) != 0) {
        if (errno != EINTR) {
            err = std::string("failed to fsync SALUS_AUDIT_LOG: ") + std::strerror(errno);
            return false;
        }
    }
    return true;
}

std::pair<std::int64_t, std::int64_t> stat_mtime(const struct stat& st) noexcept {
#if defined(__APPLE__)
    return {static_cast<std::int64_t>(st.st_mtimespec.tv_sec),
            static_cast<std::int64_t>(st.st_mtimespec.tv_nsec)};
#else
    return {static_cast<std::int64_t>(st.st_mtim.tv_sec),
            static_cast<std::int64_t>(st.st_mtim.tv_nsec)};
#endif
}

struct AuditSinkCache {
    bool valid = false;
    std::string path;
    dev_t dev = 0;
    ino_t ino = 0;
    off_t size = 0;
    std::int64_t mtime_sec = 0;
    std::int64_t mtime_nsec = 0;
    std::uint64_t next_seq = 1;
    std::string prev_hex;

    void reset() {
        valid = false;
        path.clear();
        dev = 0;
        ino = 0;
        size = 0;
        mtime_sec = 0;
        mtime_nsec = 0;
        next_seq = 1;
        prev_hex.clear();
    }
};

AuditSinkCache& audit_sink_cache() {
    static AuditSinkCache* cache = new AuditSinkCache();
    return *cache;
}
#endif

} // namespace

const char* validate_phi_reveal_reason(std::string_view reason) {
    const auto first = reason.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return "Phi.reveal() requires a non-empty audit reason [CL-10]";
    }
    const auto last = reason.find_last_not_of(" \t\r\n");
    const std::string_view trimmed = reason.substr(first, last - first + 1);
    if (!valid_utf8(trimmed)) {
        return "Phi.reveal() audit reason must be valid UTF-8 [CL-10]";
    }
    bool has_alnum = false;
    for (const unsigned char ch : trimmed) {
        if (ch < 0x20u || ch == 0x7fu) {
            return "Phi.reveal() audit reason cannot contain control characters [CL-10]";
        }
        if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= 'a' && ch <= 'z') || ch >= 0x80u) {
            has_alnum = true;
        }
    }
    if (trimmed.size() < 4) {
        return "Phi.reveal() requires a descriptive audit reason (at least 4 characters) [CL-10]";
    }
    if (!has_alnum) {
        return "Phi.reveal() requires a descriptive alphanumeric audit reason [CL-10]";
    }
    return nullptr;
}

void set_release_audit_required(bool required) noexcept {
    g_release_audit_required.store(required, std::memory_order_release);
}

bool release_audit_required() noexcept {
    return g_release_audit_required.load(std::memory_order_acquire);
}

bool write_structured_audit_sink(std::string_view event_kind, std::string_view detail, std::string* error) {
    const auto fail_sink = [&](std::string msg) {
        if (error) *error = std::move(msg);
        return false;
    };
    const char* env_req = std::getenv("SALUS_AUDIT_REQUIRED");
    const bool require_sink =
        (event_kind == "phi_reveal") &&
        (release_audit_required() || (env_req && std::string_view(env_req) == "1"));
    const char* path = std::getenv("SALUS_AUDIT_LOG");
    if (!path || *path == '\0') {
        if (require_sink) {
            return fail_sink(
                "Phi.reveal() requires SALUS_AUDIT_LOG to be set in --release or SALUS_AUDIT_REQUIRED=1 mode [CL-10]");
        }
        return true;
    }
#if defined(_WIN32)
    (void)detail;
    return fail_sink("SALUS_AUDIT_LOG requires a POSIX host");
#else
    std::lock_guard<std::mutex> mem_lock(audit_sink_mutex());
    int flags = O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    const int raw_fd = ::open(path, flags, 0600);
    if (raw_fd < 0) {
        return fail_sink(std::string("failed to open SALUS_AUDIT_LOG: ") + std::strerror(errno));
    }
    struct FdGuard {
        int fd = -1;
        bool locked = false;
        ~FdGuard() {
            if (fd >= 0) {
                if (locked) {
                    while (::flock(fd, LOCK_UN) != 0 && errno == EINTR) {}
                }
                (void)::close(fd);
            }
        }
    } guard{raw_fd, false};

    while (::flock(guard.fd, LOCK_EX) != 0) {
        if (errno != EINTR) {
            return fail_sink(std::string("failed to lock SALUS_AUDIT_LOG: ") + std::strerror(errno));
        }
    }
    guard.locked = true;

    struct stat st{};
    if (::fstat(guard.fd, &st) != 0) {
        return fail_sink(std::string("failed to stat SALUS_AUDIT_LOG: ") + std::strerror(errno));
    }
    if (!S_ISREG(st.st_mode)) {
        return fail_sink("SALUS_AUDIT_LOG must refer to a regular file");
    }
    if (st.st_size == 0) {
        (void)::fchmod(guard.fd, 0600);
    }

    AuditSinkCache& cache = audit_sink_cache();
    const auto [mt_sec, mt_nsec] = stat_mtime(st);
    const bool cache_hit = cache.valid &&
        cache.path == path &&
        cache.dev == st.st_dev &&
        cache.ino == st.st_ino &&
        cache.size == st.st_size &&
        cache.mtime_sec == mt_sec &&
        cache.mtime_nsec == mt_nsec;

    std::uint64_t next_seq = 1;
    std::string prev_hex;
    std::string err;
    if (cache_hit) {
        next_seq = cache.next_seq;
        prev_hex = cache.prev_hex;
    } else {
        cache.reset();
        std::string existing;
        if (!read_fd_all(guard.fd, existing, err)) return fail_sink(std::move(err));
        if (!verify_audit_chain(existing, next_seq, prev_hex, err)) return fail_sink(std::move(err));
    }

    std::string record = "{\"seq\":" + std::to_string(next_seq) + ",\"event\":\"";
    append_json_escaped(record, event_kind);
    record += "\",\"detail\":\"";
    append_json_escaped(record, detail);
    record += "\",\"prev\":\"";
    record += prev_hex;
    record += "\"}";
    const std::string hash = sha256_hex_string(record);
    record.pop_back();
    record += ",\"hash\":\"";
    record += hash;
    record += "\"}\n";

    if (!write_fd_all(guard.fd, record, err)) {
        cache.reset();
        return fail_sink(std::move(err));
    }

    struct stat after_st{};
    if (::fstat(guard.fd, &after_st) == 0) {
        const auto [after_sec, after_nsec] = stat_mtime(after_st);
        cache.valid = true;
        cache.path = path;
        cache.dev = after_st.st_dev;
        cache.ino = after_st.st_ino;
        cache.size = after_st.st_size;
        cache.mtime_sec = after_sec;
        cache.mtime_nsec = after_nsec;
        cache.next_seq = next_seq + 1;
        cache.prev_hex = hash;
    } else {
        cache.reset();
    }
    return true;
#endif
}

namespace {

// 첫 유니코드 스칼라의 바이트 수이며, 잘못된 인코딩이면 0이다.
std::size_t scalar_width(std::string_view text) {
    const auto lead = static_cast<unsigned char>(text.front());
    if (lead < 0x80) return 1;
    if (lead < 0xc2 || lead > 0xf4) return 0;
    const std::size_t width = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    if (text.size() < width) return 0;
    for (std::size_t i = 1; i < width; ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80) return 0;
    }
    const auto second = static_cast<unsigned char>(text[1]);
    // 과대 길이 인코딩, 서로게이트, U+10FFFF를 넘는 값을 제외한다.
    if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
        (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) return 0;
    return width;
}

} // namespace

// 멀티바이트 시퀀스의 경계와 허용 범위를 확인한다. 잘린 입력을 정상 문자로 넘기면 엔진 간 문자열 결과와 위치가 달라질 수 있다.
bool valid_utf8(std::string_view value) {
    while (!value.empty()) {
        const auto width = scalar_width(value);
        if (!width) return false;
        value.remove_prefix(width);
    }
    return true;
}

std::optional<std::string> read_bytes(std::istream& input) {
    std::string bytes;
    char buffer[4096];
    while (input.read(buffer, sizeof buffer) || input.gcount() > 0) {
        bytes.append(buffer, static_cast<std::size_t>(input.gcount()));
    }
    if (input.bad() || !input.eof()) return std::nullopt;
    return bytes;
}

bool read_text_line(std::istream& input, std::string& line) {
    line.clear();
    std::getline(input, line);
    if (input.bad() || (input.fail() && !input.eof())) return false;
    if (!input.eof()) line.push_back('\n');
    return valid_utf8(line);
}

// 필드 번호는 0부터 시작한다. 호출자가 줄 끝을 제거하거나 응답 코드를 읽을 때 같은 구분 규칙을 사용하도록 구현을 공유한다.
std::string_view text_field(std::string_view value, std::string_view separator, std::int32_t index) {
    if (index < 0) return {};
    if (separator.empty()) return index == 0 ? value : std::string_view{};
    for (std::int32_t i = 0; i < index; ++i) {
        const auto next = value.find(separator);
        if (next == std::string_view::npos) return {};
        value.remove_prefix(next + separator.size());
    }
    return value.substr(0, value.find(separator));
}

std::int32_t text_field_count(std::string_view value, std::string_view separator) {
    std::int32_t count = 1;
    if (separator.empty()) return count;
    while (count < std::numeric_limits<std::int32_t>::max()) {
        const auto next = value.find(separator);
        if (next == std::string_view::npos) break;
        value.remove_prefix(next + separator.size());
        ++count;
    }
    return count;
}

std::int32_t text_byte_len(std::string_view value) {
    constexpr auto max = static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max());
    return static_cast<std::int32_t>(std::min(value.size(), max));
}

bool text_contains_only(std::string_view value, std::string_view alphabet) {
    if (!valid_utf8(alphabet)) return false;
    while (!value.empty()) {
        const auto width = scalar_width(value);
        if (!width || alphabet.find(value.substr(0, width)) == std::string_view::npos) return false;
        value.remove_prefix(width);
    }
    return true;
}

std::string_view text_trim(std::string_view value) {
    const auto is_space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!value.empty() && is_space(value.front())) value.remove_prefix(1);
    while (!value.empty() && is_space(value.back())) value.remove_suffix(1);
    return value;
}

bool text_contains(std::string_view value, std::string_view needle) {
    return value.find(needle) != std::string_view::npos;
}

bool text_starts_with(std::string_view value, std::string_view prefix) {
    return value.starts_with(prefix);
}

bool text_ends_with(std::string_view value, std::string_view suffix) {
    return value.ends_with(suffix);
}

std::string text_replace(std::string_view value, std::string_view from, std::string_view to) {
    if (from.empty()) return std::string(value);
    std::string out;
    out.reserve(value.size());
    std::size_t pos = 0;
    while (pos < value.size()) {
        const auto found = value.find(from, pos);
        if (found == std::string_view::npos) {
            out.append(value.substr(pos));
            break;
        }
        out.append(value.substr(pos, found - pos));
        out.append(to);
        pos = found + from.size();
    }
    return out;
}

std::int32_t text_byte_at(std::string_view value, std::int32_t index) {
    if (index < 0 || static_cast<std::size_t>(index) >= value.size()) return -1;
    return static_cast<std::int32_t>(static_cast<unsigned char>(value[static_cast<std::size_t>(index)]));
}

std::string text_slice(std::string_view value, std::int32_t start, std::int32_t end) {
    const auto n = static_cast<std::int32_t>(value.size());
    std::int32_t s = start < 0 ? 0 : (start > n ? n : start);
    std::int32_t e = end < s ? s : (end > n ? n : end);
    // Align start and end to UTF-8 codepoint boundaries in O(1) without ever pulling back
    // across ASCII or invalid bytes if non-UTF-8 data were ever encountered.
    auto align_utf8_boundary = [&](std::int32_t idx, std::int32_t floor_idx) -> std::int32_t {
        if (idx <= floor_idx || idx >= n) return idx;
        if ((static_cast<unsigned char>(value[static_cast<std::size_t>(idx)]) & 0xC0u) != 0x80u) return idx;
        std::int32_t p = idx;
        int steps = 0;
        while (p > floor_idx && steps < 3 &&
               (static_cast<unsigned char>(value[static_cast<std::size_t>(p)]) & 0xC0u) == 0x80u) {
            --p;
            ++steps;
        }
        const auto lead = static_cast<unsigned char>(value[static_cast<std::size_t>(p)]);
        if (lead >= 0xC2u && lead <= 0xF4u) {
            const std::size_t w = scalar_width(value.substr(static_cast<std::size_t>(p)));
            if (w > 0 && p + static_cast<std::int32_t>(w) > idx) {
                return p;
            }
        }
        return idx;
    };
    s = align_utf8_boundary(s, 0);
    e = align_utf8_boundary(e, s);
    return std::string(value.substr(static_cast<std::size_t>(s), static_cast<std::size_t>(e - s)));
}

std::int32_t text_index_of(std::string_view value, std::string_view needle) {
    const auto pos = value.find(needle);
    return pos == std::string_view::npos ? -1 : static_cast<std::int32_t>(pos);
}

namespace {

// 외부 입력은 호스트의 소수점 표기나 FFI가 남긴 반올림 방향에 의존하지 않는다.
struct DecimalLocale {
#ifdef _WIN32
    _locale_t handle = _create_locale(LC_NUMERIC, "C");
    ~DecimalLocale() { if (handle) _free_locale(handle); }
    float parse(const char* text, char** end) const { return _strtof_l(text, end, handle); }
#else
    locale_t handle = newlocale(LC_NUMERIC_MASK, "C", nullptr);
    ~DecimalLocale() { if (handle) freelocale(handle); }
    float parse(const char* text, char** end) const { return strtof_l(text, end, handle); }
#endif
};

} // namespace

std::optional<std::int64_t> parse_decimal_scalar(std::string_view value, std::int32_t scalar_kind) {
    if (value.empty()) return std::nullopt;
    if (scalar_kind == 5) {
#if defined(__clang__)
        // FFI가 비정규 수를 0으로 처리하도록 설정해도 비트 검사가 실수 비교로 바뀌지 않게 한다.
#pragma STDC FENV_ACCESS ON
#endif
        std::size_t pos = 0;
        if (value[pos] == '-') ++pos;
        if (pos >= value.size() || value[pos] < '0' || value[pos] > '9') return std::nullopt;
        while (pos < value.size() && value[pos] >= '0' && value[pos] <= '9') ++pos;
        if (pos < value.size() && value[pos] == '.') {
            ++pos;
            if (pos >= value.size() || value[pos] < '0' || value[pos] > '9') return std::nullopt;
            while (pos < value.size() && value[pos] >= '0' && value[pos] <= '9') ++pos;
        }
        const auto significand = value.substr(0, pos);
        if (pos < value.size() && (value[pos] == 'e' || value[pos] == 'E')) {
            ++pos;
            if (pos < value.size() && (value[pos] == '+' || value[pos] == '-')) ++pos;
            if (pos >= value.size() || value[pos] < '0' || value[pos] > '9') return std::nullopt;
            while (pos < value.size() && value[pos] >= '0' && value[pos] <= '9') ++pos;
        }
        if (pos != value.size()) return std::nullopt;
        static const DecimalLocale decimal;
        if (!decimal.handle) return std::nullopt;
        const std::string digits(value);
        char* end = nullptr;
        const int mode = std::fegetround();
        if (mode < 0 || (mode != FE_TONEAREST && std::fesetround(FE_TONEAREST))) return std::nullopt;
        const float parsed = decimal.parse(digits.c_str(), &end);
        if (mode != FE_TONEAREST && std::fesetround(mode)) return std::nullopt;
        if (end != digits.c_str() + digits.size() || !std::isfinite(parsed)) return std::nullopt;
        // ERANGE는 유효한 비정규 수에도 설정된다. 가수가 0이 아닌데 0으로 사라진 경우만 거부한다.
        const auto bits = std::bit_cast<std::uint32_t>(parsed);
        if ((bits & 0x7fffffffu) == 0 && significand.find_first_of("123456789") != std::string_view::npos)
            return std::nullopt;
        return static_cast<std::int64_t>(bits);
    }
    bool allow_negative = false;
    std::int64_t min_val = 0;
    std::int64_t max_val = 0;
    switch (scalar_kind) {
    case 0: // u8
        min_val = 0;
        max_val = 255;
        break;
    case 1: // u16
        min_val = 0;
        max_val = 65535;
        break;
    case 2: // u32
        min_val = 0;
        max_val = 4294967295LL;
        break;
    case 3: // i32
        allow_negative = true;
        min_val = std::numeric_limits<std::int32_t>::min();
        max_val = std::numeric_limits<std::int32_t>::max();
        break;
    case 4: // i64
        allow_negative = true;
        min_val = std::numeric_limits<std::int64_t>::min();
        max_val = std::numeric_limits<std::int64_t>::max();
        break;
    case 6: // i8
        allow_negative = true;
        min_val = std::numeric_limits<std::int8_t>::min();
        max_val = std::numeric_limits<std::int8_t>::max();
        break;
    case 7: // i16
        allow_negative = true;
        min_val = std::numeric_limits<std::int16_t>::min();
        max_val = std::numeric_limits<std::int16_t>::max();
        break;
    default:
        return std::nullopt;
    }

    bool negative = false;
    std::size_t i = 0;
    if (value[0] == '-') {
        if (!allow_negative || value.size() == 1) return std::nullopt;
        negative = true;
        i = 1;
    }
    std::uint64_t magnitude = 0;
    const std::uint64_t limit = negative
        ? static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1ULL
        : static_cast<std::uint64_t>(max_val);
    for (; i < value.size(); ++i) {
        const char c = value[i];
        if (c < '0' || c > '9') return std::nullopt;
        const auto digit = static_cast<std::uint64_t>(c - '0');
        if (magnitude > (limit - digit) / 10ULL) return std::nullopt;
        magnitude = magnitude * 10ULL + digit;
    }
    std::int64_t result = 0;
    if (negative) {
        if (magnitude == static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) + 1ULL) {
            result = std::numeric_limits<std::int64_t>::min();
        } else {
            result = -static_cast<std::int64_t>(magnitude);
        }
    } else {
        result = static_cast<std::int64_t>(magnitude);
    }
    if (result < min_val || result > max_val) return std::nullopt;
    return result;
}

std::string encode_utf8_scalar(std::uint32_t codepoint) {
    const bool valid = codepoint <= 0x10FFFFu && (codepoint < 0xD800u || codepoint > 0xDFFFu);
    assert(valid && "invalid Unicode scalar value in encode_utf8_scalar");
    if (!valid) {
        return "\xEF\xBF\xBD"; // U+FFFD replacement fallback if reached with invariant violation
    }
    std::string out;
    if (codepoint <= 0x7Fu) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
        out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
        out.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
        out.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
    return out;
}

std::string format_char_literal(std::uint32_t codepoint) {
    switch (codepoint) {
    case '\0': return "'\\0'";
    case '\n': return "'\\n'";
    case '\r': return "'\\r'";
    case '\t': return "'\\t'";
    case '\\': return "'\\\\'";
    case '\'': return "'\\''";
    default: break;
    }
    if (codepoint < 0x20u || codepoint == 0x7Fu || (codepoint >= 0x80u && codepoint <= 0x9Fu) ||
        codepoint > 0x10FFFFu || (codepoint >= 0xD800u && codepoint <= 0xDFFFu)) {
        static constexpr char kHex[] = "0123456789ABCDEF";
        std::string hex;
        for (int shift = 28; shift >= 0; shift -= 4) {
            const auto nib = (codepoint >> shift) & 0xFu;
            if (nib != 0 || !hex.empty() || shift == 0) hex.push_back(kHex[nib]);
        }
        return "'\\u{" + hex + "}'";
    }
    return "'" + encode_utf8_scalar(codepoint) + "'";
}

bool text_parse_int_ok(std::string_view value, std::int32_t scalar_kind) {
    return parse_decimal_scalar(value, scalar_kind).has_value();
}

std::int64_t text_parse_int_value(std::string_view value, std::int32_t scalar_kind) {
    const auto parsed = parse_decimal_scalar(value, scalar_kind);
    return parsed ? *parsed : 0;
}

} // namespace salus

extern "C" const char* salus_audit_validate_phi_reason(const char* text, std::int64_t size) {
    if (size < 0 || (size > 0 && !text)) {
        return "Phi.reveal() requires a non-empty audit reason [CL-10]";
    }
    const std::string_view reason =
        size == 0 ? std::string_view{} : std::string_view(text, static_cast<std::size_t>(size));
    return salus::validate_phi_reveal_reason(reason);
}
