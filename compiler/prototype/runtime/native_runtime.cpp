#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "duration.hpp"
#include "integer_unit_convert.hpp"
#include "native_error.hpp"
#include "scalar_io.hpp"

#include <algorithm>
#include <cfenv>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

#ifndef _WIN32
#include <pthread.h>
#include <sys/resource.h>
#if defined(__linux__)
#include <sys/prctl.h>
#elif defined(__APPLE__)
#include <sys/types.h>
#include <sys/ptrace.h>
#endif
#endif

namespace {

struct FfiFenvSnapshot {
    std::fenv_t env;
    int round;
    std::uint64_t ftz_bits;
};
static_assert(sizeof(FfiFenvSnapshot) <= 128);

std::uint64_t read_fp_ftz_bits() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    std::uint32_t mxcsr = 0;
    __asm__ __volatile__("stmxcsr %0" : "=m"(mxcsr));
    return static_cast<std::uint64_t>(mxcsr & 0x8040u);
#elif defined(__aarch64__) || defined(_M_ARM64)
    std::uint64_t fpcr = 0;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
    return fpcr & (1ULL << 24);
#else
    return 0;
#endif
}

void restore_fp_ftz_bits(std::uint64_t saved) noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    std::uint32_t mxcsr = 0;
    __asm__ __volatile__("stmxcsr %0" : "=m"(mxcsr));
    mxcsr = (mxcsr & ~0x8040u) | (static_cast<std::uint32_t>(saved) & 0x8040u);
    __asm__ __volatile__("ldmxcsr %0" : : "m"(mxcsr));
#elif defined(__aarch64__) || defined(_M_ARM64)
    std::uint64_t fpcr = 0;
    __asm__ __volatile__("mrs %0, fpcr" : "=r"(fpcr));
    fpcr = (fpcr & ~(1ULL << 24)) | (saved & (1ULL << 24));
    __asm__ __volatile__("msr fpcr, %0" : : "r"(fpcr));
#else
    (void)saved;
#endif
}

} // namespace

namespace salus::native {

const RecordHooks* g_record_hooks = nullptr;

namespace {

int parse_configured_call_limit() {
    const char* raw = std::getenv("SALUS_CALL_LIMIT");
    if (!raw || !*raw) return 0;
    const std::string_view sv(raw);
    if (sv == "0" || sv == "unlimited") return 0;
    char* end = nullptr;
    const long long val = std::strtoll(raw, &end, 10);
    if (end == raw || *end != '\0' || val <= 0 || val > 100000000LL) return 0;
    return static_cast<int>(val);
}

struct ThreadStackBounds {
    std::uintptr_t bottom = 0;
    std::uintptr_t real_bottom = 0;
    std::uintptr_t top = 0;
    std::size_t normal_margin = 0;
    std::size_t cleanup_margin = 0;
    bool valid = false;

    ThreadStackBounds() {
#ifndef _WIN32
        void* addr = nullptr;
        std::size_t size = 0;
        std::uintptr_t stack_top = 0;
#if defined(__APPLE__)
        addr = pthread_get_stackaddr_np(pthread_self());
        size = pthread_get_stacksize_np(pthread_self());
        stack_top = reinterpret_cast<std::uintptr_t>(addr);
#elif defined(__linux__)
        pthread_attr_t attr{};
        if (pthread_getattr_np(pthread_self(), &attr) == 0) {
            if (pthread_attr_getstack(&attr, &addr, &size) == 0 && addr != nullptr && size > 0) {
                stack_top = reinterpret_cast<std::uintptr_t>(addr) + size;
            }
            (void)pthread_attr_destroy(&attr);
        }
#endif
#if defined(__SANITIZE_ADDRESS__)
        constexpr bool is_asan = true;
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
        constexpr bool is_asan = true;
#else
        constexpr bool is_asan = false;
#endif
#else
        constexpr bool is_asan = false;
#endif
        constexpr std::size_t kMaxWindow = is_asan ? (4u << 20) : (8u << 20);
        if (stack_top != 0 && size > 0) {
            const std::size_t eff_size = std::min(size, kMaxWindow);
            if (eff_size <= stack_top) {
                top = stack_top;
                bottom = stack_top - eff_size;
                real_bottom = (size <= stack_top) ? (stack_top - size) : 0;
                normal_margin = is_asan ? std::min<std::size_t>(256u << 10, eff_size / 3u)
                                        : std::min<std::size_t>(128u << 10, eff_size / 4u);
                cleanup_margin = is_asan ? std::min<std::size_t>(96u << 10, eff_size / 6u)
                                         : std::min<std::size_t>(48u << 10, eff_size / 8u);
                valid = true;
            }
        }
#endif
    }
};

} // namespace

bool check_call_guard(std::int32_t depth, bool in_destructor, const char* name,
                      const void* caller_fp, std::string& out_message) {
    static const int configured_limit = parse_configured_call_limit();
    if (configured_limit > 0) {
        const int limit = configured_limit + (in_destructor ? salus::cleanup_call_reserve : 0);
        if (depth >= limit) {
            out_message = "recursion limit of " + std::to_string(limit) +
                          " nested calls exceeded in `" + (name ? name : "") + "`";
            return false;
        }
    }
    thread_local const ThreadStackBounds bounds;
    if (bounds.valid && caller_fp != nullptr) {
        const std::uintptr_t sp = reinterpret_cast<std::uintptr_t>(caller_fp);
        if (sp >= bounds.real_bottom && sp <= bounds.top) {
            const std::uintptr_t floor =
                bounds.bottom + (in_destructor ? bounds.cleanup_margin : bounds.normal_margin);
            if (sp < floor) {
                out_message = "stack overflow: call stack guard exceeded in `" +
                              std::string(name ? name : "") + "`";
                return false;
            }
        }
    }
    return true;
}

} // namespace salus::native

// 정수/부동소수점 연산, 제어 흐름, 호출은 생성된 LLVM 모듈에 있다.
// 이 호스트 호출은 바이트 문자열, I/O, 프로세스 종료를 처리한다.
extern "C" {

std::int32_t salus_duration_from_secs(double seconds, std::int64_t* nanos) {
    return static_cast<std::int32_t>(salus::round_duration_seconds(seconds, *nanos));
}

std::int32_t salus_i32_checked_convert(std::int32_t value, std::uint64_t num, std::uint64_t den,
                                       std::int32_t overflow, std::int32_t* out) {
    std::int32_t converted = 0;
    const bool ok = salus::eval_int_checked_convert(value, num, den, overflow, converted);
    if (ok && out) *out = converted;
    return ok ? 1 : 0;
}

std::int32_t salus_i64_checked_convert(std::int64_t value, std::uint64_t num, std::uint64_t den,
                                       std::int32_t overflow, std::int64_t* out) {
    std::int64_t converted = 0;
    const bool ok = salus::eval_int_checked_convert(value, num, den, overflow, converted);
    if (ok && out) *out = converted;
    return ok ? 1 : 0;
}

std::int32_t salus_i32_round_convert(std::int32_t value, std::uint64_t num, std::uint64_t den,
                                     std::int32_t overflow, std::int32_t mode, std::int32_t* out) {
    std::int32_t converted = 0;
    const bool ok = salus::eval_int_round_convert(value, num, den, overflow, mode, converted);
    if (ok && out) *out = converted;
    return ok ? 1 : 0;
}

std::int32_t salus_i64_round_convert(std::int64_t value, std::uint64_t num, std::uint64_t den,
                                     std::int32_t overflow, std::int32_t mode, std::int64_t* out) {
    std::int64_t converted = 0;
    const bool ok = salus::eval_int_round_convert(value, num, den, overflow, mode, converted);
    if (ok && out) *out = converted;
    return ok ? 1 : 0;
}

void salus_write_i32(std::int32_t n) { std::cout << std::to_string(n) << '\n'; }
void salus_write_i32_quantity(std::int32_t n, const char* unit, std::int64_t size) {
    std::cout << std::to_string(n) << ' ';
    std::cout.write(unit, size).put('\n');
}
void salus_write_u32(std::uint32_t n) { std::cout << std::to_string(n) << '\n'; }
void salus_write_u64(std::uint64_t n) { std::cout << std::to_string(n) << '\n'; }
void salus_write_char(std::uint32_t codepoint) {
    const std::string utf8 = salus::encode_utf8_scalar(codepoint);
    std::cout.write(utf8.data(), static_cast<std::streamsize>(utf8.size())).put('\n');
}
void salus_write_i64(std::int64_t n) { std::cout << std::to_string(n) << '\n'; }
void salus_write_i64_quantity(std::int64_t n, const char* unit, std::int64_t size) {
    std::cout << std::to_string(n) << ' ';
    std::cout.write(unit, size).put('\n');
}
void salus_write_f32(float n, const char* unit, std::int64_t size) {
    std::cout << salus::format_float32(n);
    if (size) std::cout.put(' ').write(unit, size);
    std::cout.put('\n');
}
void salus_write_f64(double n) { std::cout << salus::format_number(n) << '\n'; }
void salus_write_quantity(double n, const char* unit, std::int64_t size) {
    std::cout << salus::format_number(n) << ' ';
    std::cout.write(unit, size).put('\n');
}
void salus_write_bool(std::int32_t yes) { std::cout << (yes ? "true\n" : "false\n"); }
void salus_write_point(double x, double y, double z, const char* name, std::int64_t size) {
    std::cout << salus::format_point(std::string_view(name, size), {x, y, z}) << '\n';
}
void salus_write_text(const char* text, std::int64_t size) {
    std::cout.write(text, size).put('\n');
}

std::int32_t salus_text_equal(const char* a, std::int64_t an, const char* b, std::int64_t bn) {
    return std::string_view(a, an) == std::string_view(b, bn);
}

void salus_audit(const char* text, std::int64_t size) {
    std::cout.flush();
    std::cerr << salus::audit_line(std::string_view(text, size));
}

const char* salus_audit_event(const char* kind, const char* text, std::int64_t size) {
    static thread_local std::string last_error;
    if (size < 0 || (size > 0 && !text)) {
        last_error = "invalid audit payload";
        return last_error.c_str();
    }
    const std::string_view kind_sv = kind ? std::string_view(kind) : std::string_view("trace_audit");
    const std::string_view text_sv =
        size == 0 ? std::string_view{} : std::string_view(text, static_cast<std::size_t>(size));
    std::string sink_err;
    if (!salus::write_structured_audit_sink(kind_sv, text_sv, &sink_err)) {
        last_error = std::move(sink_err);
        return last_error.c_str();
    }
    std::cout.flush();
    std::cerr << salus::audit_line(text_sv);
    std::cerr.flush();
    return nullptr;
}

// 생성된 코드에서 받은 파일·행·열을 사용해 인터프리터와 같은 위치에 실행 오류를 보고한다.
void salus_report_error(const char* source, std::int32_t line, std::int32_t col, const char* message) {
    std::cout.flush();
    std::cerr << source << ':' << line << ':' << col << ": [E_RUNTIME] " << message << '\n';
}

// 되감기 없는 모듈의 패닉은 여기서 곧바로 끝난다. 기록 중이면 원래 진단보다 먼저 그 위치로 게시한다.
[[noreturn]] void salus_fail(const char* source, std::int32_t line, std::int32_t col, const char* message) {
    salus::native::notify_terminal_panic(source, line, col);
    salus_report_error(source, line, col, message);
    salus::native::notify_terminal_note();
    std::exit(1);
}

static bool reject_release_recording_args(int argc, const char* const* argv) {
    for (int i = 1; i < argc; ++i) {
        if (!argv || !argv[i]) continue;
        const std::string_view arg(argv[i]);
        if (arg == "--record" || arg == "--embed-input") {
            std::cerr << "salus: executables built with --release do not support execution recording; "
                         "rebuild without --release\n";
            return true;
        }
    }
    return false;
}

void salus_release_harden() {
    salus::set_release_audit_required(true);
#ifndef _WIN32
    struct rlimit rl{0, 0};
    (void)::setrlimit(RLIMIT_CORE, &rl);
#endif
}

void salus_release_harden_anti_attach() {
#ifndef _WIN32
#if defined(__linux__)
    (void)::prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
#elif defined(__APPLE__) && defined(PT_DENY_ATTACH)
    (void)::ptrace(PT_DENY_ATTACH, 0, nullptr, 0);
#endif
#endif
}

std::int32_t salus_native_main_release(int argc, const char* const* argv, std::int32_t (*entry)()) {
    if (reject_release_recording_args(argc, argv)) return 2;
    salus_release_harden();
    try {
        (void)entry();
        return 0;
    } catch (const salus::native::Panic& panic) {
        salus_report_error(panic.source, panic.pos.line, panic.pos.column, panic.message.c_str());
        return 1;
    }
}

std::int32_t salus_native_main_result_release(int argc, const char* const* argv, std::int32_t (*entry)()) {
    if (reject_release_recording_args(argc, argv)) return 2;
    salus_release_harden();
    try {
        return entry();
    } catch (const salus::native::Panic& panic) {
        salus_report_error(panic.source, panic.pos.line, panic.pos.column, panic.message.c_str());
        return 1;
    }
}

void salus_ffi_fenv_save(void* buf) {
    if (!buf) return;
    FfiFenvSnapshot snap{};
    std::fegetenv(&snap.env);
    snap.round = std::fegetround();
    snap.ftz_bits = read_fp_ftz_bits();
    std::memcpy(buf, &snap, sizeof(snap));
}

void salus_ffi_fenv_restore(void* buf, const char* fn_name) {
    if (!buf) return;
    FfiFenvSnapshot snap{};
    std::memcpy(&snap, buf, sizeof(snap));
    const int after_round = std::fegetround();
    const std::uint64_t after_ftz = read_fp_ftz_bits();
    std::fesetenv(&snap.env);
    if (after_ftz != snap.ftz_bits) restore_fp_ftz_bits(snap.ftz_bits);
    if (after_round != snap.round || after_ftz != snap.ftz_bits) {
        std::cerr << "[W_FP_ENV] extern \"C\" call `" << (fn_name ? fn_name : "")
                  << "` altered floating-point rounding/FTZ mode; restored [CL-69]\n";
    }
}

void salus_check_call_fail(std::int32_t depth, const char* name, const char* source,
                           std::int32_t line, std::int32_t col) {
    std::string message;
    if (!salus::native::check_call_guard(depth, false, name, __builtin_frame_address(0), message)) {
        salus_fail(source, line, col, message.c_str());
    }
}

} // extern "C"
