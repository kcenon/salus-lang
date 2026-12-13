#pragma once

#include "syntax.hpp"

#include <cstdint>
#include <string>

namespace salus::native {

// 발생 위치와 오류 종류를 정리 경로 너머로 전달한다. 런타임이 진단을 출력할 때 원래 Salus 소스의 위치를 사용할 수 있다.
struct Panic {
    const char* source;
    Position pos;
    std::string message;
};

} // namespace salus::native

extern "C" void salus_report_error(const char*, std::int32_t, std::int32_t, const char*);
