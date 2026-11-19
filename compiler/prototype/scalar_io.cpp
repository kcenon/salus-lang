#include "scalar_io.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <istream>
#include <limits>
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
        // libc++ sets failbit on underflow even when it read the right subnormal.
        // Keep the failure check for overflow, which can clamp to the largest finite value.
        if (back == value && (!in.fail() || std::fpclassify(back) == FP_SUBNORMAL)) {
            break;
        }
    }
    return candidate;
}

std::string format_point(std::string_view type_name, const std::array<double, 3>& mm) {
    return std::string(type_name) + "(" + format_number(mm[0]) + " mm, " +
           format_number(mm[1]) + " mm, " + format_number(mm[2]) + " mm)";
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

namespace {

// Number of bytes in the first Unicode scalar, or zero for an ill-formed encoding.
std::size_t scalar_width(std::string_view text) {
    const auto lead = static_cast<unsigned char>(text.front());
    if (lead < 0x80) return 1;
    if (lead < 0xc2 || lead > 0xf4) return 0;
    const std::size_t width = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
    if (text.size() < width) return 0;
    for (std::size_t i = 1; i < width; ++i) {
        if ((static_cast<unsigned char>(text[i]) & 0xc0) != 0x80) return 0;
    }
    const auto second = static_cast<unsigned char>(text[1]);
    // Exclude overlong encodings, surrogates and values above U+10FFFF.
    if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
        (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) return 0;
    return width;
}

} // namespace

bool valid_utf8(std::string_view value) {
    while (!value.empty()) {
        const auto width = scalar_width(value);
        if (!width) return false;
        value.remove_prefix(width);
    }
    return true;
}

std::optional<std::string> read_bytes(std::istream& input) {
    std::string bytes;
    char buffer[8192];
    while (input.read(buffer, sizeof buffer) || input.gcount() > 0) {
        bytes.append(buffer, static_cast<std::size_t>(input.gcount()));
    }
    if (input.bad() || !input.eof()) return std::nullopt;
    return bytes;
}

bool read_text_line(std::istream& input, std::string& line) {
    line.clear();
    std::getline(input, line);
    if (input.bad() || (input.fail() && !input.eof())) return false;
    if (!input.eof()) line.push_back('\n');
    return valid_utf8(line);
}

std::string_view text_field(std::string_view value, std::string_view separator, std::int32_t index) {
    if (index < 0) return {};
    if (separator.empty()) return index == 0 ? value : std::string_view{};
    for (std::int32_t i = 0; i < index; ++i) {
        const auto next = value.find(separator);
        if (next == std::string_view::npos) return {};
        value.remove_prefix(next + separator.size());
    }
    return value.substr(0, value.find(separator));
}

std::int32_t text_field_count(std::string_view value, std::string_view separator) {
    std::int32_t count = 1;
    if (separator.empty()) return count;
    while (count < std::numeric_limits<std::int32_t>::max()) {
        const auto next = value.find(separator);
        if (next == std::string_view::npos) break;
        value.remove_prefix(next + separator.size());
        ++count;
    }
    return count;
}

std::int32_t text_byte_len(std::string_view value) {
    constexpr auto max = static_cast<std::size_t>(std::numeric_limits<std::int32_t>::max());
    return static_cast<std::int32_t>(std::min(value.size(), max));
}

bool text_contains_only(std::string_view value, std::string_view alphabet) {
    if (!valid_utf8(alphabet)) return false;
    while (!value.empty()) {
        const auto width = scalar_width(value);
        if (!width || alphabet.find(value.substr(0, width)) == std::string_view::npos) return false;
        value.remove_prefix(width);
    }
    return true;
}

} // namespace salus
