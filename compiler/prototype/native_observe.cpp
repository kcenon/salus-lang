#include "trace_hit.hpp"
#include "scalar_io.hpp"
#include "syntax.hpp"

#include <cstdint>
#include <iostream>

// 별도의 아카이브 멤버이다. 관찰 호출이 없는 빌드는 이를 절대 링크하지 않는다.
extern "C" {

// 일반 출력을 먼저 비우고 관측 채널에 Salus 소스 위치를 기록한다. 실행 결과와 관측이 한 출력 파일에 섞여도 순서를 비교할 수 있다.
void salus_hit(const char* point, std::int32_t line, std::int32_t col) {
    std::cout.flush();
    std::cerr << salus::legacy_hit_line(point, line, col);
}

// 로컬 모듈을 연결한 프로그램의 적중이다. path는 생성된 모듈이 상수로 넣은 그 파일의 진단 경로이므로
// 실행할 때 소스 파일이 옮겨졌거나 지워져도 같은 줄을 쓴다. 전역 경로 표를 두지 않는다.
void salus_hit_at(const char* point, const char* path, std::int32_t file, std::int32_t line, std::int32_t col) {
    std::cout.flush();
    std::cerr << salus::linked_hit_line(point, file < 0 ? 0u : static_cast<std::uint32_t>(file), path, line, col);
}
void salus_result_i32(std::int32_t n) {
    std::cout.flush();
    std::cerr << "result i32:" << n << '\n';
}
void salus_result_unit() {
    std::cout.flush();
    std::cerr << "result unit\n";
}

void salus_result_checked(std::int32_t value, std::int32_t trace) {
    std::cout.flush();
    salus::report_entry_outcome({salus::EntryKind::Checked, value}, std::cerr, trace ? &std::cerr : nullptr);
}

} // extern "C"
