#include "scalar_io.hpp"

#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>

namespace salus {

// Formats a magnitude: exact integers without a fraction, otherwise the
// shortest general-form representation that round-trips. Locale independent.
std::string format_number(double value) {
    if (value == 0.0) {
        return "0"; // Also normalises negative zero (e.g. from flip_xy).
    }
    if (std::fabs(value) < 1e15 && std::trunc(value) == value) {
        std::ostringstream os;
        os.imbue(std::locale::classic());
        os << std::fixed << std::setprecision(0) << value;
        return os.str();
    }
    std::string candidate;
    for (int precision = 1; precision <= 17; ++precision) {
        std::ostringstream os;
        os.imbue(std::locale::classic());
        os << std::setprecision(precision) << value;
        candidate = os.str();
        std::istringstream in(candidate);
        in.imbue(std::locale::classic());
        double back = 0.0;
        in >> back;
        if (!in.fail() && back == value) {
            break;
        }
    }
    return candidate;
}

std::string audit_line(std::string_view label) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string line = "audit:";
    for (std::size_t i = 0; i < label.size(); ++i) {
        const auto rest = label.substr(i);
        if (rest.starts_with("\xc2\x85")) { // Unicode NEXT LINE.
            line += "\\u0085";
            ++i;
            continue;
        }
        if (rest.starts_with("\xe2\x80\xa8") || rest.starts_with("\xe2\x80\xa9")) {
            line += rest[2] == '\xa8' ? "\\u2028" : "\\u2029";
            i += 2;
            continue;
        }
        const char c = label[i];
        const auto byte = static_cast<unsigned char>(c);
        if (c == '\\') {
            line += "\\\\";
        } else if (byte < 0x20 || byte == 0x7f) {
            line += "\\u00";
            line += hex[byte >> 4];
            line += hex[byte & 0xf];
        } else {
            line += c;
        }
    }
    line += '\n';
    return line;
}

} // namespace salus
