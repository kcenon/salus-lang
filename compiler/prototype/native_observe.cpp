#include <cstdint>
#include <iostream>

// 별도의 아카이브 멤버이다. 관찰 호출이 없는 빌드는 이를 절대 링크하지 않는다.
extern "C" {

// 일반 출력을 먼저 비우고 관측 채널에 Salus 소스 위치를 기록한다. 실행 결과와 관측이 한 출력 파일에 섞여도 순서를 비교할 수 있다.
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
