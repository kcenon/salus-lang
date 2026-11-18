#pragma once

#include "syntax.hpp"

#include <cstdint>
#include <string>

namespace salus::native {

struct Panic {
    const char* source;
    Position pos;
    std::string message;
};

} // namespace salus::native

extern "C" void salus_report_error(const char*, std::int32_t, std::int32_t, const char*);
