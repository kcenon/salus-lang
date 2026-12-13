#include "mir.hpp"
#include "syntax.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

namespace {
std::string escape_salus_str(const uint8_t* data, size_t size) {
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size && i < 2048; ++i) {
        unsigned char c = data[i];
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c >= 0x20 && c < 0x7f) out.push_back(static_cast<char>(c));
    }
    return out;
}
} // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    std::string val = escape_salus_str(data, size);
    std::string src =
        "module fuzz.http;\n"
        "extern \"C\" {\n"
        "    fn salus_rt_http_request(m: str, h: str, p: i32, path: str, ct: str, b: str, t: i32) -> i32;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let path: str = \"" + val + "\";\n"
        "    salus_rt_http_request(\"GET\", \"127.0.0.1\", 8080, path, \"text/plain\", \"\", 1000)\n"
        "}\n";
    try {
        auto program = salus::parse(src);
        salus::check(program, /*require_main=*/true);
        (void)salus::mir::lower(program, /*debug=*/false);
    } catch (const salus::Diagnostic&) {
    }
    return 0;
}
