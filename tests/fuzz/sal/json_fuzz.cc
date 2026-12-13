#include "mir.hpp"
#include "syntax.hpp"

#include <cstddef>
#include <cstdint>
#include <sstream>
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
    std::string doc = escape_salus_str(data, size);
    std::string src =
        "module fuzz.json;\n"
        "fn main() {\n"
        "    let doc: str = \"" + doc + "\";\n"
        "    let v: i32 = json::valid(doc);\n"
        "    if v == 1 {\n"
        "        let _h: i32 = json::has(doc, \"a\");\n"
        "        let _s: i32 = json::is_str(doc, \"a\");\n"
        "    }\n"
        "}\n";
    try {
        auto program = salus::parse(src);
        salus::check(program, /*require_main=*/true);
        std::ostringstream out, audit;
        salus::execute(program, out, audit);
        (void)salus::mir::lower(program, /*debug=*/false);
    } catch (const salus::Diagnostic&) {
    }
    return 0;
}
