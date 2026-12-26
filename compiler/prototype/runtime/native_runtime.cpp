#include "duration.hpp"
#include "integer_unit_convert.hpp"
#include "native_error.hpp"
#include "scalar_io.hpp"

#include <cfenv>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

#ifndef _WIN32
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

} // extern "C"
