#include <cstdint>
#include <iostream>

// A separate archive member. A build without observation calls never links it.
extern "C" {

void salus_hit(const char* point, std::int32_t line, std::int32_t col) {
    std::cout.flush();
    std::cerr << "hit " << point << ' ' << line << ':' << col << '\n';
}
void salus_result_i32(std::int32_t n) {
    std::cout.flush();
    std::cerr << "result i32:" << n << '\n';
}
void salus_result_unit() {
    std::cout.flush();
    std::cerr << "result unit\n";
}

} // extern "C"
