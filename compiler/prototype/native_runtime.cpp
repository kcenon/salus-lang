#include "scalar_io.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string_view>

// The integer/float operations, control flow and calls reside in the generated
// LLVM module. These host calls handle byte strings, I/O and process exit.
extern "C" {

void salus_write_i32(std::int32_t n) { std::cout << std::to_string(n) << '\n'; }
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

void salus_report_error(const char* source, std::int32_t line, std::int32_t col, const char* message) {
    std::cout.flush();
    std::cerr << source << ':' << line << ':' << col << ": [E_RUNTIME] " << message << '\n';
}

[[noreturn]] void salus_fail(const char* source, std::int32_t line, std::int32_t col, const char* message) {
    salus_report_error(source, line, col, message);
    std::exit(1);
}

} // extern "C"
