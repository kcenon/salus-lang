#include "cli_lsp.hpp"
#include "cli_file.hpp"

#include "analysis.hpp"
#include "editor_text.hpp"
#include "format.hpp"
#include "modules.hpp"
#include "navigation.hpp"
#include "project.hpp"
#include "replay_fingerprint.hpp"
#include "syntax.hpp"
#include "version.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace salus::cli {
namespace {

// Minimal, strict JSON value representation for LSP JSON-RPC 2.0 framing.
struct Json {
    using Object = std::map<std::string, Json>;
    using Array = std::vector<Json>;
    using Value = std::variant<std::nullptr_t, bool, std::int64_t, std::string, Array, Object>;
    Value v = nullptr;

    bool is_null() const { return std::holds_alternative<std::nullptr_t>(v); }
    bool is_bool() const { return std::holds_alternative<bool>(v); }
    bool is_int() const { return std::holds_alternative<std::int64_t>(v); }
    bool is_string() const { return std::holds_alternative<std::string>(v); }
    bool is_array() const { return std::holds_alternative<Array>(v); }
    bool is_object() const { return std::holds_alternative<Object>(v); }

    bool as_bool(bool fallback = false) const {
        return is_bool() ? std::get<bool>(v) : fallback;
    }

    std::int64_t as_int(std::int64_t fallback = 0) const {
        return is_int() ? std::get<std::int64_t>(v) : fallback;
    }
    const std::string& as_string() const {
        static const std::string empty;
        return is_string() ? std::get<std::string>(v) : empty;
    }
    const Array& as_array() const {
        static const Array empty;
        return is_array() ? std::get<Array>(v) : empty;
    }
    const Object& as_object() const {
        static const Object empty;
        return is_object() ? std::get<Object>(v) : empty;
    }
    const Json* get(const std::string& key) const {
        if (!is_object()) return nullptr;
        const auto& obj = std::get<Object>(v);
        const auto it = obj.find(key);
        return it == obj.end() ? nullptr : &it->second;
    }
};

class JsonParser {
public:
    explicit JsonParser(std::string_view src) : src_(src) {}

    std::optional<Json> parse() {
        skip_ws();
        auto val = parse_value();
        if (!val) return std::nullopt;
        skip_ws();
        return val;
    }

private:
    std::string_view src_;
    std::size_t pos_ = 0;

    void skip_ws() {
        while (pos_ < src_.size() &&
               (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' || src_[pos_] == '\n')) {
            ++pos_;
        }
    }

    static constexpr int kMaxDepth = 64;
    int depth_ = 0;

    std::optional<Json> parse_value() {
        if (depth_ >= kMaxDepth) return std::nullopt;
        ++depth_;
        struct Guard { int& d; ~Guard() { --d; } } guard{depth_};
        skip_ws();
        if (pos_ >= src_.size()) return std::nullopt;
        const char ch = src_[pos_];
        if (ch == '"') {
            auto s = parse_string();
            if (!s) return std::nullopt;
            return Json{std::move(*s)};
        }
        if (ch == '{') return parse_object();
        if (ch == '[') return parse_array();
        if (ch == 't' && src_.substr(pos_, 4) == "true") { pos_ += 4; return Json{true}; }
        if (ch == 'f' && src_.substr(pos_, 5) == "false") { pos_ += 5; return Json{false}; }
        if (ch == 'n' && src_.substr(pos_, 4) == "null") { pos_ += 4; return Json{nullptr}; }
        if (ch == '-' || std::isdigit(static_cast<unsigned char>(ch))) return parse_number();
        return std::nullopt;
    }

    std::optional<std::string> parse_string() {
        if (pos_ >= src_.size() || src_[pos_] != '"') return std::nullopt;
        ++pos_;
        std::string out;
        while (pos_ < src_.size()) {
            const char c = src_[pos_++];
            if (c == '"') return out;
            if (c == '\\') {
                if (pos_ >= src_.size()) return std::nullopt;
                const char esc = src_[pos_++];
                switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    auto parse_hex4 = [&](std::uint32_t& out_u) -> bool {
                        if (pos_ + 4 > src_.size()) return false;
                        std::uint32_t val = 0;
                        for (int k = 0; k < 4; ++k) {
                            const char h = src_[pos_++];
                            val <<= 4;
                            if (h >= '0' && h <= '9') val |= static_cast<std::uint32_t>(h - '0');
                            else if (h >= 'a' && h <= 'f') val |= static_cast<std::uint32_t>(10 + h - 'a');
                            else if (h >= 'A' && h <= 'F') val |= static_cast<std::uint32_t>(10 + h - 'A');
                            else return false;
                        }
                        out_u = val;
                        return true;
                    };
                    std::uint32_t code = 0;
                    if (!parse_hex4(code)) return std::nullopt;
                    if (code >= 0xD800u && code <= 0xDBFFu && pos_ + 6 <= src_.size() &&
                        src_[pos_] == '\\' && src_[pos_ + 1] == 'u') {
                        const std::size_t saved_pos = pos_;
                        pos_ += 2;
                        std::uint32_t low = 0;
                        if (parse_hex4(low) && low >= 0xDC00u && low <= 0xDFFFu) {
                            code = 0x10000u + (((code - 0xD800u) << 10) | (low - 0xDC00u));
                        } else {
                            pos_ = saved_pos;
                        }
                    }
                    if (code < 0x80u) {
                        out.push_back(static_cast<char>(code));
                    } else if (code < 0x800u) {
                        out.push_back(static_cast<char>(0xC0u | (code >> 6)));
                        out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                    } else if (code < 0x10000u) {
                        out.push_back(static_cast<char>(0xE0u | (code >> 12)));
                        out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
                        out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                    } else {
                        out.push_back(static_cast<char>(0xF0u | (code >> 18)));
                        out.push_back(static_cast<char>(0x80u | ((code >> 12) & 0x3Fu)));
                        out.push_back(static_cast<char>(0x80u | ((code >> 6) & 0x3Fu)));
                        out.push_back(static_cast<char>(0x80u | (code & 0x3Fu)));
                    }
                    break;
                }
                default: return std::nullopt;
                }
            } else {
                out.push_back(c);
            }
        }
        return std::nullopt;
    }

    std::optional<Json> parse_number() {
        const std::size_t start = pos_;
        if (src_[pos_] == '-') ++pos_;
        while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) ++pos_;
        if (pos_ < src_.size() && (src_[pos_] == '.' || src_[pos_] == 'e' || src_[pos_] == 'E')) {
            while (pos_ < src_.size() &&
                   (std::isdigit(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '.' ||
                    src_[pos_] == 'e' || src_[pos_] == 'E' || src_[pos_] == '+' || src_[pos_] == '-')) {
                ++pos_;
            }
        }
        try {
            return Json{static_cast<std::int64_t>(std::stoll(std::string(src_.substr(start, pos_ - start))))};
        } catch (...) {
            return Json{std::int64_t{0}};
        }
    }

    std::optional<Json> parse_array() {
        ++pos_; // '['
        Json::Array arr;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') { ++pos_; return Json{std::move(arr)}; }
        for (;;) {
            auto elem = parse_value();
            if (!elem) return std::nullopt;
            arr.push_back(std::move(*elem));
            skip_ws();
            if (pos_ >= src_.size()) return std::nullopt;
            if (src_[pos_] == ']') { ++pos_; return Json{std::move(arr)}; }
            if (src_[pos_] != ',') return std::nullopt;
            ++pos_;
        }
    }

    std::optional<Json> parse_object() {
        ++pos_; // '{'
        Json::Object obj;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') { ++pos_; return Json{std::move(obj)}; }
        for (;;) {
            skip_ws();
            auto key = parse_string();
            if (!key) return std::nullopt;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') return std::nullopt;
            ++pos_;
            auto val = parse_value();
            if (!val) return std::nullopt;
            obj.insert_or_assign(std::move(*key), std::move(*val));
            skip_ws();
            if (pos_ >= src_.size()) return std::nullopt;
            if (src_[pos_] == '}') { ++pos_; return Json{std::move(obj)}; }
            if (src_[pos_] != ',') return std::nullopt;
            ++pos_;
        }
    }
};

std::string json_serialize(const Json& j) {
    if (j.is_null()) return "null";
    if (std::holds_alternative<bool>(j.v)) return std::get<bool>(j.v) ? "true" : "false";
    if (j.is_int()) return std::to_string(std::get<std::int64_t>(j.v));
    if (j.is_string()) return salus::editor::json_quoted(std::get<std::string>(j.v));
    if (j.is_array()) {
        std::string out = "[";
        const auto& a = j.as_array();
        for (std::size_t i = 0; i < a.size(); ++i) {
            if (i) out.push_back(',');
            out += json_serialize(a[i]);
        }
        out.push_back(']');
        return out;
    }
    std::string out = "{";
    bool first = true;
    for (const auto& [k, val] : j.as_object()) {
        if (!first) out.push_back(',');
        first = false;
        out += salus::editor::json_quoted(k);
        out.push_back(':');
        out += json_serialize(val);
    }
    out.push_back('}');
    return out;
}

std::optional<std::string> read_lsp_message(std::istream& in) {
    std::size_t content_length = 0;
    bool got_header = false;
    std::string header_line;
    while (std::getline(in, header_line)) {
        if (!header_line.empty() && header_line.back() == '\r') header_line.pop_back();
        if (header_line.empty()) break;
        const std::string prefix = "Content-Length:";
        if (header_line.size() >= prefix.size()) {
            bool match = true;
            for (std::size_t i = 0; i < prefix.size(); ++i) {
                if (std::tolower(static_cast<unsigned char>(header_line[i])) !=
                    std::tolower(static_cast<unsigned char>(prefix[i]))) {
                    match = false;
                    break;
                }
            }
            if (match) {
                std::string num = header_line.substr(prefix.size());
                const auto first = num.find_first_not_of(" \t");
                if (first == std::string::npos) return std::nullopt;
                std::string trimmed = num.substr(first);
                while (!trimmed.empty() && (trimmed.back() == ' ' || trimmed.back() == '\t')) trimmed.pop_back();
                if (trimmed.empty() || !std::all_of(trimmed.begin(), trimmed.end(),
                                                    [](unsigned char c) { return std::isdigit(c) != 0; })) {
                    return std::nullopt;
                }
                constexpr std::size_t kMaxLspMessageBytes = 16u * 1024u * 1024u;
                try {
                    const auto parsed = std::stoull(trimmed);
                    if (parsed > kMaxLspMessageBytes) return std::nullopt;
                    content_length = static_cast<std::size_t>(parsed);
                    got_header = true;
                } catch (...) {
                    return std::nullopt;
                }
            }
        }
    }
    if (!got_header) return std::nullopt;
    std::string body(content_length, '\0');
    in.read(body.data(), static_cast<std::streamsize>(content_length));
    if (static_cast<std::size_t>(in.gcount()) != content_length) return std::nullopt;
    return body;
}

void send_lsp_message(std::ostream& out, const std::string& payload) {
    out << "Content-Length: " << payload.size() << "\r\n\r\n" << payload;
    out.flush();
}

void send_response(std::ostream& out, const Json& id, const std::string& result_json) {
    send_lsp_message(out, "{\"jsonrpc\":\"2.0\",\"id\":" + json_serialize(id) + ",\"result\":" + result_json + "}");
}

void send_error(std::ostream& out, const Json& id, int code, const std::string& message) {
    send_lsp_message(out, "{\"jsonrpc\":\"2.0\",\"id\":" + json_serialize(id) +
                              ",\"error\":{\"code\":" + std::to_string(code) +
                              ",\"message\":" + salus::editor::json_quoted(message) + "}}");
}

bool is_windows_drive_path(std::string_view p) {
    return p.size() >= 2 && std::isalpha(static_cast<unsigned char>(p[0])) != 0 && p[1] == ':' &&
           (p.size() == 2 || p[2] == '/' || p[2] == '\\');
}

int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

std::string percent_decode(std::string_view raw) {
    std::string decoded;
    decoded.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%' && i + 2 < raw.size()) {
            const int hi = hex_nibble(raw[i + 1]);
            const int lo = hex_nibble(raw[i + 2]);
            if (hi >= 0 && lo >= 0) {
                decoded.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        decoded.push_back(raw[i]);
    }
    return decoded;
}

std::optional<std::filesystem::path> uri_to_path(std::string_view uri) {
    if (!uri.starts_with("file://")) return std::nullopt;
    std::string_view rest = uri.substr(7);
    if (rest.starts_with("localhost/")) {
        rest.remove_prefix(9); // keep leading '/'
    } else if (!rest.empty() && rest.front() != '/' && !is_windows_drive_path(rest)) {
        return std::nullopt;
    }
    std::string decoded = percent_decode(rest);
    if (decoded.size() >= 3 && decoded[0] == '/' &&
        std::isalpha(static_cast<unsigned char>(decoded[1])) != 0 && decoded[2] == ':' &&
        (decoded.size() == 3 || decoded[3] == '/' || decoded[3] == '\\')) {
        decoded.erase(0, 1);
        decoded[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(decoded[0])));
    } else if (is_windows_drive_path(decoded)) {
        decoded[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(decoded[0])));
    }
    return std::filesystem::path(decoded);
}

std::string path_to_uri(const std::filesystem::path& path, bool canonicalize = true) {
    std::string raw = (canonicalize ? path : path.lexically_normal()).generic_string();
    if (raw.starts_with("//?/")) raw.erase(0, 4);
    bool is_win = is_windows_drive_path(raw);
    if (canonicalize && !is_win) {
        std::error_code ec;
        const auto abs = std::filesystem::weakly_canonical(path, ec);
        if (!ec && !abs.empty()) {
            raw = abs.generic_string();
            if (raw.starts_with("//?/")) raw.erase(0, 4);
            is_win = is_windows_drive_path(raw);
        }
    }
    if (is_win) {
        raw[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(raw[0])));
    }
    std::string out = (!is_win && raw.starts_with('/')) ? "file://" : "file:///";
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (std::size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        const bool unreserved =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~' || c == '/' || (is_win && i == 1 && c == ':');
        if (unreserved) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0Fu]);
            out.push_back(kHex[c & 0x0Fu]);
        }
    }
    return out;
}

std::string normalize_path_key(const std::filesystem::path& p) {
    std::string raw = p.generic_string();
    if (raw.starts_with("//?/")) raw.erase(0, 4);
    if (is_windows_drive_path(raw)) {
        raw[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(raw[0])));
        return std::filesystem::path(raw).lexically_normal().generic_string();
    }
    std::error_code ec;
    const auto canon = std::filesystem::weakly_canonical(p, ec);
    return ec ? p.lexically_normal().generic_string() : canon.lexically_normal().generic_string();
}

std::string canonical_uri_key(const std::string& uri) {
    if (const auto p = uri_to_path(uri)) return normalize_path_key(*p);
    return uri;
}

bool is_ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

bool is_reserved_or_unsupported_ident(std::string_view word) {
    return salus::is_reserved_keyword_or_unsupported_primitive(word);
}

bool is_ident_or_utf8(char c) {
    const unsigned char u = static_cast<unsigned char>(c);
    return is_ident_char(c) || u >= 0x80u;
}

bool is_ascii_ws(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

bool preceded_by_member_sep(const std::string& masked, std::size_t abs_pos) {
    std::size_t p = std::min(abs_pos, masked.size());
    while (p > 0 && is_ascii_ws(masked[p - 1])) --p;
    if (p > 0 && masked[p - 1] == '.' && !(p >= 2 && masked[p - 2] == '.')) return true;
    if (p >= 2 && masked[p - 1] == ':' && masked[p - 2] == ':') return true;
    return false;
}

bool followed_by_single_colon(const std::string& masked, std::size_t abs_end) {
    std::size_t after = std::min(abs_end, masked.size());
    while (after < masked.size() && is_ascii_ws(masked[after])) ++after;
    return after < masked.size() && masked[after] == ':' &&
           (after + 1 >= masked.size() || masked[after + 1] != ':');
}

std::string line_at(const std::string& text, std::int64_t target_line) {
    if (target_line < 0) return {};
    std::int64_t cur = 0;
    std::size_t start = 0;
    while (cur < target_line && start < text.size()) {
        const auto nl = text.find('\n', start);
        if (nl == std::string::npos) return {};
        start = nl + 1;
        ++cur;
    }
    if (cur != target_line) return {};
    const auto end = text.find('\n', start);
    std::string line = end == std::string::npos ? text.substr(start) : text.substr(start, end - start);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return line;
}

int utf8_byte_to_utf16(std::string_view line, std::size_t byte_offset) {
    const std::size_t limit = std::min(byte_offset, line.size());
    int units = 0;
    std::size_t i = 0;
    while (i < limit) {
        const unsigned char b = static_cast<unsigned char>(line[i]);
        if (b < 0x80u) {
            units += 1;
            i += 1;
        } else if ((b & 0xE0u) == 0xC0u) {
            units += 1;
            i += 2;
        } else if ((b & 0xF0u) == 0xE0u) {
            units += 1;
            i += 3;
        } else if ((b & 0xF8u) == 0xF0u) {
            units += 2;
            i += 4;
        } else {
            units += 1;
            i += 1;
        }
    }
    return units;
}

std::size_t utf16_to_utf8_byte(std::string_view line, std::int64_t utf16_col) {
    if (utf16_col <= 0) return 0;
    std::int64_t units = 0;
    std::size_t i = 0;
    while (i < line.size() && units < utf16_col) {
        const unsigned char b = static_cast<unsigned char>(line[i]);
        std::size_t seq = 1;
        int u16 = 1;
        if (b < 0x80u) {
            seq = 1;
            u16 = 1;
        } else if ((b & 0xE0u) == 0xC0u && i + 2 <= line.size()) {
            seq = 2;
            u16 = 1;
        } else if ((b & 0xF0u) == 0xE0u && i + 3 <= line.size()) {
            seq = 3;
            u16 = 1;
        } else if ((b & 0xF8u) == 0xF0u && i + 4 <= line.size()) {
            seq = 4;
            u16 = 2;
        }
        if (units + u16 > utf16_col) break;
        units += u16;
        i += seq;
    }
    return i;
}

std::size_t utf16_pos_to_offset(const std::string& text, std::int64_t line_idx, std::int64_t ch_idx) {
    if (line_idx < 0) return 0;
    std::int64_t cur = 0;
    std::size_t start = 0;
    while (cur < line_idx && start < text.size()) {
        const auto nl = text.find('\n', start);
        if (nl == std::string::npos) return text.size();
        start = nl + 1;
        ++cur;
    }
    if (cur != line_idx) return text.size();
    const auto nl = text.find('\n', start);
    std::string_view line =
        std::string_view(text).substr(start, nl == std::string::npos ? text.size() - start : nl - start);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    return start + utf16_to_utf8_byte(line, ch_idx);
}

std::size_t codepoint_col_to_utf8_byte(std::string_view line, int one_based_col, bool has_bom) {
    std::size_t i = (has_bom && line.starts_with("\xEF\xBB\xBF")) ? 3u : 0u;
    int cp = 1;
    while (i < line.size() && cp < one_based_col) {
        const unsigned char b = static_cast<unsigned char>(line[i]);
        if (b < 0x80u) i += 1;
        else if ((b & 0xE0u) == 0xC0u && i + 2 <= line.size()) i += 2;
        else if ((b & 0xF0u) == 0xE0u && i + 3 <= line.size()) i += 3;
        else if ((b & 0xF8u) == 0xF0u && i + 4 <= line.size()) i += 4;
        else i += 1;
        ++cp;
    }
    return std::min(i, line.size());
}

int utf8_byte_to_codepoint_col(std::string_view line, std::size_t byte_offset, bool has_bom) {
    std::size_t i = (has_bom && line.starts_with("\xEF\xBB\xBF")) ? 3u : 0u;
    const std::size_t limit = std::min(byte_offset, line.size());
    int col = 1;
    while (i < limit) {
        const unsigned char b = static_cast<unsigned char>(line[i]);
        if ((b & 0xC0u) != 0x80u) ++col;
        ++i;
    }
    return col;
}

std::pair<int, int> token_span_utf16(const std::string& text, int one_based_line, int one_based_col) {
    const int line_idx = std::max(0, one_based_line - 1);
    const std::string line = line_at(text, line_idx);
    const bool has_bom = (one_based_line == 1) && text.starts_with("\xEF\xBB\xBF");
    const std::size_t start_byte = codepoint_col_to_utf8_byte(line, std::max(1, one_based_col), has_bom);
    const int start_u16 = utf8_byte_to_utf16(line, start_byte);
    if (start_byte >= line.size()) return {start_u16, start_u16 + 1};

    std::size_t end_byte = start_byte;
    const unsigned char lead = static_cast<unsigned char>(line[start_byte]);
    if (lead < 0x80u && std::isdigit(lead)) {
        while (end_byte < line.size()) {
            const char ch = line[end_byte];
            if (is_ident_char(ch)) {
                ++end_byte;
            } else if (ch == '.' && end_byte + 1 < line.size() &&
                       std::isdigit(static_cast<unsigned char>(line[end_byte + 1]))) {
                ++end_byte;
            } else {
                break;
            }
        }
    } else if ((lead < 0x80u && is_ident_char(static_cast<char>(lead))) ||
               ((lead & 0xE0u) == 0xC0u) || ((lead & 0xF0u) == 0xE0u)) {
        while (end_byte < line.size()) {
            const unsigned char c = static_cast<unsigned char>(line[end_byte]);
            if (c < 0x80u) {
                if (!is_ident_char(static_cast<char>(c))) break;
                ++end_byte;
            } else if ((c & 0xE0u) == 0xC0u && end_byte + 2 <= line.size()) {
                end_byte += 2;
            } else if ((c & 0xF0u) == 0xE0u && end_byte + 3 <= line.size()) {
                end_byte += 3;
            } else {
                break;
            }
        }
    } else if (line[start_byte] == '"') {
        ++end_byte;
        while (end_byte < line.size()) {
            if (line[end_byte] == '\\' && end_byte + 1 < line.size()) {
                end_byte += 2;
                continue;
            }
            if (line[end_byte] == '"') {
                ++end_byte;
                break;
            }
            ++end_byte;
        }
    } else {
        const std::string_view rest = std::string_view(line).substr(start_byte);
        bool matched_op = false;
        for (std::string_view op3 : {"<<=", ">>=", "..=", "#!["}) {
            if (rest.starts_with(op3)) {
                end_byte += op3.size();
                matched_op = true;
                break;
            }
        }
        if (!matched_op) {
            for (std::string_view op2 : {"::", "->", "=>", "==", "!=", "<=", ">=", "&&", "||", "<<", ">>",
                                         "..", "+=", "-=", "*=", "/=", "%=", "#["}) {
                if (rest.starts_with(op2)) {
                    end_byte += op2.size();
                    matched_op = true;
                    break;
                }
            }
        }
        if (!matched_op) {
            if (lead < 0x80u) end_byte += 1;
            else if ((lead & 0xE0u) == 0xC0u && start_byte + 2 <= line.size()) end_byte += 2;
            else if ((lead & 0xF0u) == 0xE0u && start_byte + 3 <= line.size()) end_byte += 3;
            else if ((lead & 0xF8u) == 0xF0u && start_byte + 4 <= line.size()) end_byte += 4;
            else end_byte += 1;
        }
    }
    const int end_u16 = std::max(start_u16 + 1, utf8_byte_to_utf16(line, end_byte));
    return {start_u16, end_u16};
}

struct LspRange {
    int start_line = 0;
    int start_char = 0;
    int end_line = 0;
    int end_char = 0;
    bool operator==(const LspRange&) const = default;
};

struct LspRelatedInfo {
    std::string uri;
    LspRange range;
    std::string message;
};

struct LspDiagnostic {
    LspRange range;
    std::string code;
    std::string message;
    std::vector<LspRelatedInfo> related;
};

struct LspSession {
    struct CachedDoc {
        std::string text;
        std::int64_t version = 0;
        bool has_version = false;
        std::uint64_t rev = 0;
        std::shared_ptr<const salus::Program> parsed_program;
        std::uint64_t parsed_rev = 0;
        std::shared_ptr<salus::Program> last_good_program;
        std::shared_ptr<salus::detail::Analysis> last_good_analysis;
        std::string cached_inspect_json;
        std::uint64_t inspect_rev = 0;
        std::vector<LspDiagnostic> own_diags;
        std::map<std::string, std::vector<LspDiagnostic>> foreign_diags;
        std::set<std::string> imported_uris;
        std::set<std::string> published_foreign_uris;
    };
    struct CachedModule {
        std::filesystem::file_time_type mtime{};
        std::string text;
        std::shared_ptr<const salus::Program> program;
    };
    struct CachedManifest {
        std::filesystem::file_time_type mtime{};
        std::filesystem::path project_dir;
        std::filesystem::path entry_dir;
        std::filesystem::path checks_path;
        std::optional<std::filesystem::path> requirements_path;
        std::string manifest_key;
        std::string entry_file_key;
        std::string entry_dir_key;
        std::string checks_key;
        bool valid = false;
    };
    std::unordered_map<std::string, CachedDoc> docs;
    std::unordered_map<std::string, CachedModule> module_cache;
    std::unordered_map<std::string, CachedManifest> manifest_cache;
    std::optional<std::filesystem::path> workspace_root;
    bool hierarchical_symbols = false;
    bool client_handles_missing_module_quick_fix = false;
    bool lint_enabled = true;
    bool lint_require_main = false;
    std::size_t lint_max_errors = 32;
    std::string default_indent = "    ";
    std::uint64_t global_rev = 1;
};

const std::pair<const std::string, LspSession::CachedDoc>* find_canonical_open_doc(
    const LspSession& session, const std::string& target_key,
    const std::string* pinned_uri = nullptr) {
    if (pinned_uri && canonical_uri_key(*pinned_uri) == target_key) {
        if (const auto it = session.docs.find(*pinned_uri); it != session.docs.end()) {
            return &*it;
        }
    }
    const std::pair<const std::string, LspSession::CachedDoc>* best = nullptr;
    for (const auto& entry : session.docs) {
        if (canonical_uri_key(entry.first) != target_key) continue;
        if (!best) {
            best = &entry;
            continue;
        }
        if (entry.second.rev != best->second.rev) {
            if (entry.second.rev > best->second.rev) best = &entry;
            continue;
        }
        if (entry.first < best->first) best = &entry;
    }
    return best;
}

bool is_same_or_under_key(std::string_view file_key, std::string_view dir_key) {
    if (dir_key.empty()) return false;
    if (file_key == dir_key) return true;
    if (file_key.size() > dir_key.size() && file_key.starts_with(dir_key)) {
        return dir_key.back() == '/' || file_key[dir_key.size()] == '/';
    }
    return false;
}

std::optional<LspSession::CachedManifest> resolve_project_for(
    LspSession& session, const std::filesystem::path& file_path) {
    std::error_code ec;
    std::filesystem::path dir =
        std::filesystem::is_directory(file_path, ec) ? file_path : file_path.parent_path();
    if (dir.empty()) return std::nullopt;
    const std::string file_key = normalize_path_key(file_path);
    const std::optional<std::string> ws_key =
        session.workspace_root ? std::optional<std::string>(normalize_path_key(*session.workspace_root))
                               : std::nullopt;

    for (int depth = 0; depth < 16 && !dir.empty(); ++depth) {
        std::vector<std::filesystem::path> manifests;
        for (auto it = std::filesystem::directory_iterator(dir, ec);
             !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
            if (it->is_regular_file(ec) && it->path().extension() == ".salproj") {
                manifests.push_back(it->path());
            }
        }
        ec.clear();
        std::sort(manifests.begin(), manifests.end());
        for (const auto& mp : manifests) {
            const std::string mkey = normalize_path_key(mp);
            const auto mtime = std::filesystem::last_write_time(mp, ec);
            if (ec) {
                ec.clear();
                continue;
            }
            LspSession::CachedManifest* cached = nullptr;
            if (const auto cit = session.manifest_cache.find(mkey);
                cit != session.manifest_cache.end() && cit->second.mtime == mtime) {
                cached = &cit->second;
            } else {
                LspSession::CachedManifest entry;
                entry.mtime = mtime;
                entry.project_dir = mp.parent_path();
                entry.manifest_key = mkey;
                try {
                    const auto m = salus::project::load(mp.string());
                    if (!m.entry.empty()) {
                        std::filesystem::path ep(m.entry);
                        if (ep.is_relative()) ep = mp.parent_path() / ep;
                        entry.entry_file_key = normalize_path_key(ep);
                    }
                    const std::string root_str = salus::project::module_root(m);
                    entry.entry_dir = root_str.empty() ? mp.parent_path() : std::filesystem::path(root_str);
                    entry.entry_dir_key = normalize_path_key(entry.entry_dir);
                    if (!m.checks.empty()) {
                        entry.checks_path = std::filesystem::path(m.checks);
                        entry.checks_key = normalize_path_key(entry.checks_path);
                    }
                    if (m.requirements && !m.requirements->empty()) {
                        entry.requirements_path = std::filesystem::path(*m.requirements);
                    }
                    entry.valid = true;
                } catch (...) {
                    entry.valid = false;
                }
                cached = &session.manifest_cache.insert_or_assign(mkey, std::move(entry)).first->second;
            }
            if (!cached->valid) continue;
            if (file_key == cached->manifest_key || is_same_or_under_key(file_key, cached->entry_dir_key) ||
                (!cached->checks_key.empty() && is_same_or_under_key(file_key, cached->checks_key))) {
                return *cached;
            }
        }
        const std::string dir_key = normalize_path_key(dir);
        if (ws_key && dir_key == *ws_key) break;
        const auto parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    return std::nullopt;
}

std::shared_ptr<const salus::Program> get_parsed_program(
    LspSession& session, const std::string& uri, const std::string& text) {
    const auto it = session.docs.find(uri);
    if (it != session.docs.end() && it->second.parsed_rev == it->second.rev && it->second.parsed_program) {
        return it->second.parsed_program;
    }
    try {
        auto prog = std::make_shared<salus::Program>(salus::parse(text));
        if (it != session.docs.end()) {
            it->second.parsed_program = prog;
            it->second.parsed_rev = it->second.rev;
        }
        return prog;
    } catch (...) {
        return nullptr;
    }
}

std::filesystem::path module_relative_file(std::string_view mod_name) {
    std::filesystem::path rel;
    std::size_t start = 0;
    while (start <= mod_name.size()) {
        const auto dot = mod_name.find('.', start);
        const std::size_t len = dot == std::string_view::npos ? (mod_name.size() - start) : (dot - start);
        if (len > 0) rel /= mod_name.substr(start, len);
        if (dot == std::string_view::npos) break;
        start = dot + 1;
    }
    rel += ".sal";
    return rel;
}

std::optional<std::filesystem::path> module_root_for(
    LspSession& session, std::string_view uri,
    const std::optional<std::filesystem::path>& fallback = std::nullopt,
    const std::string* pinned_uri = nullptr) {
    if (const auto p = uri_to_path(uri)) {
        if (const auto proj = resolve_project_for(session, *p)) {
            if (!proj->entry_dir.empty()) return proj->entry_dir;
        }
        const std::string target_key = normalize_path_key(*p);
        std::shared_ptr<const salus::Program> prog;
        std::optional<std::string> source_text;
        bool in_open_docs = false;
        if (const auto exact = session.docs.find(std::string(uri)); exact != session.docs.end()) {
            in_open_docs = true;
            source_text = exact->second.text;
            prog = get_parsed_program(session, exact->first, exact->second.text);
        } else if (const auto* best_doc = find_canonical_open_doc(session, target_key, pinned_uri)) {
            in_open_docs = true;
            source_text = best_doc->second.text;
            prog = get_parsed_program(session, best_doc->first, best_doc->second.text);
        }
        if (!in_open_docs) {
            std::error_code ec;
            if (std::filesystem::is_regular_file(*p, ec) && !ec) {
                const auto mtime = std::filesystem::last_write_time(*p, ec);
                const auto cit = session.module_cache.find(target_key);
                if (cit != session.module_cache.end() && !ec && cit->second.mtime == mtime) {
                    prog = cit->second.program;
                    source_text = cit->second.text;
                } else if (const auto disk_text = salus::cli::read_file(p->string())) {
                    source_text = *disk_text;
                    try {
                        auto parsed = std::make_shared<salus::Program>(salus::parse(*disk_text));
                        if (!ec) {
                            session.module_cache[target_key] = LspSession::CachedModule{mtime, *disk_text, parsed};
                        }
                        prog = std::move(parsed);
                    } catch (...) {
                    }
                }
            }
        }
        std::string mod_name;
        if (prog && !prog->module_name.empty()) {
            mod_name = prog->module_name;
        } else if (source_text) {
            const std::string masked = salus::formatting::mask_non_code(*source_text);
            std::size_t k = 0;
            while (k < masked.size() && is_ascii_ws(masked[k])) ++k;
            if (std::string_view(masked).substr(k).starts_with("module")) {
                k += 6;
                if (k < masked.size() && is_ascii_ws(masked[k])) {
                    while (k < masked.size() && is_ascii_ws(masked[k])) ++k;
                    std::size_t end = k;
                    while (end < masked.size() && (is_ident_char(masked[end]) || masked[end] == '.')) ++end;
                    if (end > k && end < masked.size()) {
                        std::size_t after = end;
                        while (after < masked.size() && is_ascii_ws(masked[after])) ++after;
                        if (after < masked.size() && masked[after] == ';') {
                            mod_name = masked.substr(k, end - k);
                        }
                    }
                }
            }
        }
        if (mod_name.find('.') != std::string::npos) {
            const auto rel = module_relative_file(mod_name).lexically_normal();
            const auto norm_p = p->lexically_normal();
            std::vector<std::filesystem::path> r_parts;
            for (const auto& c : rel) r_parts.push_back(c);
            std::vector<std::filesystem::path> p_parts;
            for (const auto& c : norm_p) p_parts.push_back(c);
            if (!r_parts.empty() && r_parts.size() < p_parts.size() &&
                std::equal(r_parts.rbegin(), r_parts.rend(), p_parts.rbegin())) {
                std::filesystem::path stripped = norm_p;
                for (std::size_t i = 0; i < r_parts.size(); ++i) {
                    stripped = stripped.parent_path();
                }
                if (!stripped.empty()) return stripped;
            }
        }
        if (p->has_parent_path()) return p->parent_path();
    }
    return fallback ? fallback : session.workspace_root;
}

std::optional<std::filesystem::path> workspace_scan_root(LspSession& session, std::string_view uri) {
    if (session.workspace_root) return session.workspace_root;
    if (const auto p = uri_to_path(uri)) {
        if (const auto proj = resolve_project_for(session, *p)) {
            if (!proj->project_dir.empty()) return proj->project_dir;
        }
        if (p->has_parent_path()) return p->parent_path();
    }
    return std::nullopt;
}

struct ResolvedModuleView {
    std::string uri;
    std::string path;
    std::string text;
    std::shared_ptr<const salus::Program> program;
};

salus::modules::Reader make_doc_reader(const LspSession& session) {
    std::unordered_map<std::string, std::string> open_by_path;
    open_by_path.reserve(session.docs.size() * 2);
    std::unordered_map<std::string, const std::pair<const std::string, LspSession::CachedDoc>*> best_by_key;
    for (const auto& entry : session.docs) {
        if (const auto p = uri_to_path(entry.first)) {
            const std::string key = normalize_path_key(*p);
            const auto [it, inserted] = best_by_key.emplace(key, &entry);
            if (!inserted) {
                if (entry.second.rev != it->second->second.rev) {
                    if (entry.second.rev > it->second->second.rev) it->second = &entry;
                } else if (entry.first < it->second->first) {
                    it->second = &entry;
                }
            }
        }
    }
    for (const auto& [key, entry] : best_by_key) {
        open_by_path.emplace(key, entry->second.text);
        if (const auto p = uri_to_path(entry->first)) {
            open_by_path.emplace(p->lexically_normal().generic_string(), entry->second.text);
        }
    }
    return [open_by_path = std::move(open_by_path)](const std::string& raw_path) -> std::optional<std::string> {
        const std::filesystem::path p(raw_path);
        if (const auto it = open_by_path.find(normalize_path_key(p)); it != open_by_path.end()) {
            return it->second;
        }
        if (const auto it = open_by_path.find(p.lexically_normal().generic_string()); it != open_by_path.end()) {
            return it->second;
        }
        return salus::cli::read_file(raw_path);
    };
}

bool same_document_uri(std::string_view a, std::string_view b) {
    if (a == b) return true;
    const auto pa = uri_to_path(a);
    const auto pb = uri_to_path(b);
    return pa && pb && normalize_path_key(*pa) == normalize_path_key(*pb);
}

std::string resolve_open_or_file_uri(const LspSession& session, const std::filesystem::path& p) {
    const std::string key = normalize_path_key(p);
    if (const auto* best = find_canonical_open_doc(session, key)) return best->first;
    return path_to_uri(p, false);
}

std::vector<std::filesystem::path> module_candidate_paths(
    const LspSession& session, const std::string& mod_name,
    const std::optional<std::filesystem::path>& root, bool allow_workspace_fallback = true) {
    std::vector<std::filesystem::path> candidates;
    if (mod_name.empty()) return candidates;
    if (mod_name.starts_with("salus.")) {
        if (const auto p = salus::modules::find_stdlib_file(mod_name, root ? root : session.workspace_root)) {
            candidates.push_back(*p);
        }
    } else if (!salus::is_library_import(mod_name)) {
        const std::filesystem::path rel = module_relative_file(mod_name);
        if (root) candidates.push_back(*root / rel);
        if (allow_workspace_fallback && session.workspace_root && session.workspace_root != root) {
            candidates.push_back(*session.workspace_root / rel);
        }
    }
    return candidates;
}

bool module_file_exists(
    const LspSession& session, const std::string& mod_name,
    const std::optional<std::filesystem::path>& root,
    bool allow_workspace_fallback = true, const std::string* pinned_uri = nullptr) {
    for (const auto& cand : module_candidate_paths(session, mod_name, root, allow_workspace_fallback)) {
        const std::string key = normalize_path_key(cand);
        if (find_canonical_open_doc(session, key, pinned_uri) != nullptr) return true;
        std::error_code ec;
        if (std::filesystem::is_regular_file(cand, ec) && !ec) return true;
    }
    return false;
}

std::optional<ResolvedModuleView> resolve_imported_module(
    LspSession& session, const std::string& mod_name, const std::optional<std::filesystem::path>& root,
    bool allow_workspace_fallback = true, const std::string* pinned_uri = nullptr) {
    if (mod_name.empty()) return std::nullopt;
    const auto candidates = module_candidate_paths(session, mod_name, root, allow_workspace_fallback);

    for (const auto& cand : candidates) {
        const std::string key = normalize_path_key(cand);
        // Prefer canonical open buffer in session.docs (pinned requesting URI if same file, else highest rev).
        if (const auto* best = find_canonical_open_doc(session, key, pinned_uri)) {
            if (auto prog = get_parsed_program(session, best->first, best->second.text)) {
                return ResolvedModuleView{best->first, cand.string(), best->second.text, std::move(prog)};
            }
            return std::nullopt;
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(cand, ec) || ec) continue;
        const auto mtime = std::filesystem::last_write_time(cand, ec);
        if (!ec) {
            if (const auto cit = session.module_cache.find(key);
                cit != session.module_cache.end() && cit->second.mtime == mtime && cit->second.program) {
                return ResolvedModuleView{path_to_uri(cand), cand.string(), cit->second.text, cit->second.program};
            }
        }
        const auto text = salus::cli::read_file(cand.string());
        if (!text) continue;
        try {
            auto prog = std::make_shared<salus::Program>(salus::parse(*text));
            LspSession::CachedModule entry{mtime, *text, prog};
            session.module_cache[key] = entry;
            return ResolvedModuleView{path_to_uri(cand), cand.string(), entry.text, std::move(prog)};
        } catch (...) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

struct ParsedImports {
    std::unordered_map<std::string, std::string> aliases;
    struct Selected {
        std::string module_name;
        std::string orig_name;
        std::string local_name;
        bool reexported = false;
        bool has_alias = false;
        salus::Position member_pos{};
        salus::Position alias_pos{};
    };
    std::vector<Selected> selections;
    std::vector<std::string> wildcards;
};

ParsedImports parse_import_info(LspSession& session, const std::string& uri, const std::string& text,
                                const std::string* pinned_uri = nullptr) {
    ParsedImports info;
    if (const auto prog = get_parsed_program(session, uri, text)) {
        const auto root = module_root_for(session, uri, session.workspace_root, pinned_uri);
        const std::string* active_pin = pinned_uri ? pinned_uri : &uri;
        for (const auto& imp : prog->imports) {
            if (!imp.selective() && imp.reexports.empty()) {
                const auto dot = imp.name.rfind('.');
                if (dot != std::string::npos) {
                    const std::string parent = imp.name.substr(0, dot);
                    const std::string member = imp.name.substr(dot + 1);
                    const bool local_mod = module_file_exists(session, imp.name, root, false, active_pin);
                    const bool local_parent =
                        !local_mod && module_file_exists(session, parent, root, false, active_pin);
                    if (local_parent ||
                        (!local_mod && !module_file_exists(session, imp.name, root, true, active_pin) &&
                         module_file_exists(session, parent, root, true, active_pin))) {
                        info.selections.push_back(
                            {parent, member, imp.alias.empty() ? member : imp.alias,
                             false, !imp.alias.empty(), imp.member_pos, imp.alias_pos});
                        continue;
                    }
                }
                info.aliases[std::string(imp.qualifier())] = imp.name;
            } else if (!imp.alias.empty()) {
                info.aliases[imp.alias] = imp.name;
            }
            for (const auto& sel : imp.selections) {
                info.selections.push_back(
                    {imp.name, sel.member.name, sel.binding().name, false,
                     !sel.alias.name.empty(), sel.member.pos, sel.alias.pos});
            }
            for (const auto& rx : imp.reexports) {
                info.selections.push_back(
                    {imp.name, rx.member.name, rx.binding().name, true,
                     !rx.alias.name.empty(), rx.member.pos, rx.alias.pos});
            }
            if (imp.wildcard) info.wildcards.push_back(imp.name);
        }
        return info;
    }
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos) continue;
        std::string_view sv(line.data() + first, line.size() - first);
        if (sv.starts_with("export ")) {
            sv.remove_prefix(7);
            while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
        }
        if (!sv.starts_with("import ") && !sv.starts_with("import\t")) continue;
        sv.remove_prefix(6);
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
        const auto semi = sv.find(';');
        if (semi != std::string_view::npos) sv = sv.substr(0, semi);
        std::size_t mod_end = 0;
        while (mod_end < sv.size() && (is_ident_char(sv[mod_end]) || sv[mod_end] == '.')) ++mod_end;
        if (mod_end == 0) continue;
        const std::string mod(sv.substr(0, mod_end));
        if (mod_end < sv.size() && sv[mod_end] == '{') continue;
        std::string alias = mod;
        if (const auto dot = mod.rfind('.'); dot != std::string::npos) alias = mod.substr(dot + 1);
        std::string_view rest = sv.substr(mod_end);
        while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
        if (rest.starts_with("as ") || rest.starts_with("as\t")) {
            rest.remove_prefix(2);
            while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.remove_prefix(1);
            std::size_t aend = 0;
            while (aend < rest.size() && is_ident_char(rest[aend])) ++aend;
            if (aend > 0) alias = std::string(rest.substr(0, aend));
        }
        info.aliases[alias] = mod;
    }
    return info;
}

std::unordered_map<std::string, std::string> parse_import_aliases(
    LspSession& session, const std::string& uri, const std::string& text) {
    return parse_import_info(session, uri, text).aliases;
}

std::optional<std::pair<std::string, std::string>> qualified_ident_at(
    const std::string& text, std::int64_t line_idx, std::int64_t ch_idx, const std::string* masked_text = nullptr) {
    const std::string line = line_at(text, line_idx);
    if (line.empty() || ch_idx < 0) return std::nullopt;
    const std::string owned_masked = masked_text ? std::string{} : salus::formatting::mask_non_code(text);
    const std::string& masked = masked_text ? *masked_text : owned_masked;
    if (masked.size() != text.size()) return std::nullopt;
    std::size_t pos = std::min(utf16_pos_to_offset(text, line_idx, ch_idx), masked.size());
    if (pos == masked.size() || !is_ident_or_utf8(masked[pos])) {
        if (pos > 0 && is_ident_or_utf8(masked[pos - 1])) --pos;
        else return std::nullopt;
    }
    std::size_t id_start = pos;
    while (id_start > 0 && is_ident_or_utf8(masked[id_start - 1])) --id_start;
    std::size_t id_end = pos;
    while (id_end < masked.size() && is_ident_or_utf8(masked[id_end])) ++id_end;
    if (id_end <= id_start) return std::nullopt;

    std::size_t p = id_start;
    while (p > 0 && is_ascii_ws(masked[p - 1])) --p;
    if (p < 2 || masked[p - 1] != ':' || masked[p - 2] != ':') return std::nullopt;
    p -= 2;
    while (p > 0 && is_ascii_ws(masked[p - 1])) --p;
    if (p == 0 || !is_ident_or_utf8(masked[p - 1])) return std::nullopt;
    std::size_t qual_end = p;
    std::size_t qual_start = qual_end;
    while (qual_start > 0 && is_ident_or_utf8(masked[qual_start - 1])) --qual_start;
    if (qual_end <= qual_start) return std::nullopt;
    if (preceded_by_member_sep(masked, qual_start)) return std::nullopt;
    return std::make_pair(masked.substr(qual_start, qual_end - qual_start),
                          masked.substr(id_start, id_end - id_start));
}

std::string make_completion_item(const std::string& label, int kind, const std::string& detail = {}) {
    std::string out = "{\"label\":" + salus::editor::json_quoted(label) + ",\"kind\":" + std::to_string(kind);
    if (!detail.empty()) out += ",\"detail\":" + salus::editor::json_quoted(detail);
    out.push_back('}');
    return out;
}

bool starts_with_icase(std::string_view text, std::string_view prefix) {
    if (prefix.size() > text.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(text[i])) !=
            std::tolower(static_cast<unsigned char>(prefix[i]))) {
            return false;
        }
    }
    return true;
}

std::string inspect_document_json(LspSession& session, const std::string& uri, const std::string& text) {
    const auto doc_it = session.docs.find(uri);
    if (doc_it != session.docs.end() && doc_it->second.inspect_rev == session.global_rev &&
        !doc_it->second.cached_inspect_json.empty()) {
        return doc_it->second.cached_inspect_json;
    }
    std::ostringstream os;
    try {
        salus::navigation::inspect(text, os, module_root_for(session, uri, session.workspace_root));
    } catch (...) {
        return "{\"symbols\":[],\"occurrences\":[]}";
    }
    const std::string json_out = os.str();
    if (doc_it != session.docs.end()) {
        doc_it->second.cached_inspect_json = json_out;
        doc_it->second.inspect_rev = session.global_rev;
    }
    return json_out;
}

std::string format_fn_detail(const salus::Function& fn, std::string_view display_name = {}) {
    std::string sig = "fn ";
    sig += display_name.empty() ? std::string_view(fn.name) : display_name;
    sig.push_back('(');
    for (std::size_t i = 0; i < fn.params.size(); ++i) {
        if (i) sig += ", ";
        if (fn.params[i].name == "self" && !fn.params[i].type.name.empty() &&
            fn.params[i].type.name.front() == '&') {
            sig += fn.params[i].type.name;
        } else if (fn.params[i].name == "self") {
            sig += "self";
        } else {
            sig += fn.params[i].name + ": " + fn.params[i].type.name;
        }
    }
    sig += ")";
    if (!fn.result.name.empty() && fn.result.name != "void") sig += " -> " + fn.result.name;
    return sig;
}

const salus::Expr* find_outer_expr_in_span(const salus::Expr& expr, int target_line, int col_start, int col_end) {
    if (expr.pos.file == 0 && expr.pos.line == target_line &&
        expr.pos.column >= col_start && expr.pos.column < col_end) {
        return &expr;
    }
    for (const auto& arg : expr.args) {
        if (const auto* hit = find_outer_expr_in_span(arg, target_line, col_start, col_end)) return hit;
    }
    for (const auto& st : expr.body) {
        for (const auto& val : st.values) {
            if (const auto* hit = find_outer_expr_in_span(val, target_line, col_start, col_end)) return hit;
        }
        if (st.function) {
            for (const auto& fst : st.function->body) {
                for (const auto& val : fst.values) {
                    if (const auto* hit = find_outer_expr_in_span(val, target_line, col_start, col_end)) return hit;
                }
            }
        }
    }
    return nullptr;
}

const salus::Expr* find_expr_in_program(const salus::Program& prog, int target_line, int col_start, int col_end) {
    for (const auto& fn : prog.functions) {
        for (const auto& c : fn.contracts) {
            if (const auto* hit = find_outer_expr_in_span(c.predicate, target_line, col_start, col_end)) return hit;
        }
        for (const auto& st : fn.body) {
            for (const auto& val : st.values) {
                if (const auto* hit = find_outer_expr_in_span(val, target_line, col_start, col_end)) return hit;
            }
            if (st.function) {
                for (const auto& fst : st.function->body) {
                    for (const auto& val : fst.values) {
                        if (const auto* hit = find_outer_expr_in_span(val, target_line, col_start, col_end)) return hit;
                    }
                }
            }
        }
    }
    for (const auto& cst : prog.constants) {
        if (cst.initializer) {
            if (const auto* hit = find_outer_expr_in_span(*cst.initializer, target_line, col_start, col_end)) {
                return hit;
            }
        }
    }
    return nullptr;
}

const salus::Expr* find_named_expr_in_fn(const salus::Expr& expr, std::string_view name) {
    if (expr.kind == salus::Expr::Kind::Name && expr.text == name) return &expr;
    for (const auto& arg : expr.args) {
        if (const auto* hit = find_named_expr_in_fn(arg, name)) return hit;
    }
    for (const auto& st : expr.body) {
        for (const auto& val : st.values) {
            if (const auto* hit = find_named_expr_in_fn(val, name)) return hit;
        }
    }
    return nullptr;
}

std::optional<salus::detail::Type> infer_type_from_last_good(
    const LspSession::CachedDoc* cached_doc, std::string_view recv_text, int target_line) {
    if (!cached_doc || !cached_doc->last_good_program || !cached_doc->last_good_analysis) return std::nullopt;
    const auto& prog = *cached_doc->last_good_program;
    const auto& analysis = *cached_doc->last_good_analysis;
    const salus::Function* enclosing = nullptr;
    for (const auto& fn : prog.functions) {
        if (fn.pos.file == 0 && fn.pos.line <= target_line) {
            if (!enclosing || fn.pos.line >= enclosing->pos.line) enclosing = &fn;
        }
    }
    if (!enclosing) return std::nullopt;
    for (const auto& st : enclosing->body) {
        if (st.pos.line < target_line && st.name == recv_text) {
            if (const auto lit = analysis.locals.find(&st); lit != analysis.locals.end()) return lit->second;
        }
        for (const auto& val : st.values) {
            if (const auto* ne = find_named_expr_in_fn(val, recv_text)) {
                if (const auto eit = analysis.exprs.find(ne); eit != analysis.exprs.end()) return eit->second.type;
            }
        }
    }
    if (const auto sit = analysis.signatures.find(enclosing); sit != analysis.signatures.end()) {
        for (std::size_t i = 0; i < enclosing->params.size() && i < sit->second.params.size(); ++i) {
            if (enclosing->params[i].name == recv_text) return sit->second.params[i];
        }
    }
    return std::nullopt;
}

struct LineOffsetIndex {
    struct LineCache {
        bool computed = false;
        bool is_ascii = true;
        std::size_t bom_len = 0;
        std::size_t total_cps = 0;
        std::vector<std::size_t> cp_checkpoints;
    };

    std::vector<std::size_t> line_starts;
    mutable std::vector<LineCache> cache;
    bool has_bom = false;

    explicit LineOffsetIndex(const std::string& text) {
        has_bom = text.starts_with("\xEF\xBB\xBF");
        line_starts.push_back(0);
        std::size_t pos = 0;
        while (pos < text.size()) {
            const auto nl = text.find('\n', pos);
            if (nl == std::string::npos) break;
            line_starts.push_back(nl + 1);
            pos = nl + 1;
        }
        cache.resize(line_starts.size());
    }

    std::size_t offset(const std::string& text, int one_based_line, int one_based_col) const {
        if (one_based_line <= 0) return text.size();
        const std::size_t idx = static_cast<std::size_t>(one_based_line - 1);
        if (idx >= line_starts.size()) return text.size();
        const std::size_t start = line_starts[idx];
        const std::size_t raw_end =
            (idx + 1 < line_starts.size()) ? (line_starts[idx + 1] - 1) : text.size();
        std::string_view line_slice = std::string_view(text).substr(start, raw_end - start);
        if (!line_slice.empty() && line_slice.back() == '\r') line_slice.remove_suffix(1);

        auto& lc = cache[idx];
        if (!lc.computed) {
            lc.computed = true;
            lc.bom_len = (idx == 0 && has_bom && line_slice.starts_with("\xEF\xBB\xBF")) ? 3u : 0u;
            bool ascii = true;
            for (std::size_t p = lc.bom_len; p < line_slice.size(); ++p) {
                if (static_cast<unsigned char>(line_slice[p]) >= 0x80u) {
                    ascii = false;
                    break;
                }
            }
            lc.is_ascii = ascii;
            if (!ascii) {
                std::size_t p = lc.bom_len;
                std::size_t cp0 = 0;
                while (p < line_slice.size()) {
                    if ((cp0 % 64u) == 0u) lc.cp_checkpoints.push_back(p);
                    const unsigned char b = static_cast<unsigned char>(line_slice[p]);
                    if (b < 0x80u) p += 1;
                    else if ((b & 0xE0u) == 0xC0u && p + 2 <= line_slice.size()) p += 2;
                    else if ((b & 0xF0u) == 0xE0u && p + 3 <= line_slice.size()) p += 3;
                    else if ((b & 0xF8u) == 0xF0u && p + 4 <= line_slice.size()) p += 4;
                    else p += 1;
                    ++cp0;
                }
                lc.total_cps = cp0;
            }
        }

        const std::size_t col0 = static_cast<std::size_t>(std::max(1, one_based_col) - 1);
        if (lc.is_ascii) {
            return start + std::min(lc.bom_len + col0, line_slice.size());
        }
        if (col0 >= lc.total_cps || lc.cp_checkpoints.empty()) {
            return start + line_slice.size();
        }
        const std::size_t bucket = col0 / 64u;
        std::size_t p = lc.cp_checkpoints[bucket];
        std::size_t cp = bucket * 64u;
        while (p < line_slice.size() && cp < col0) {
            const unsigned char b = static_cast<unsigned char>(line_slice[p]);
            if (b < 0x80u) p += 1;
            else if ((b & 0xE0u) == 0xC0u && p + 2 <= line_slice.size()) p += 2;
            else if ((b & 0xF0u) == 0xE0u && p + 3 <= line_slice.size()) p += 3;
            else if ((b & 0xF8u) == 0xF0u && p + 4 <= line_slice.size()) p += 4;
            else p += 1;
            ++cp;
        }
        return start + std::min(p, line_slice.size());
    }
};

struct LspLexState {
    enum class FrameKind { FString, InterpCode };
    struct Frame {
        FrameKind kind = FrameKind::FString;
        int brace_depth = 0;
    };
    static constexpr std::size_t kMaxStackDepth = 65536;
    std::vector<Frame> stack;
    std::vector<std::size_t> interp_open_braces;
    bool in_str = false;
    bool in_line_comment = false;
    int block_comment_depth = 0;
};

inline bool is_lsp_ident_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

bool advance_lex_state(const std::string& text, std::size_t& i, LspLexState& st,
                       std::unordered_map<std::size_t, std::size_t>* brace_pairs = nullptr) {
    const char c = text[i];
    if (st.in_line_comment) {
        if (c == '\n') st.in_line_comment = false;
        return true;
    }
    if (st.block_comment_depth > 0) {
        if (c == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            ++st.block_comment_depth;
            ++i;
        } else if (c == '*' && i + 1 < text.size() && text[i + 1] == '/') {
            --st.block_comment_depth;
            ++i;
        }
        return true;
    }
    if (st.in_str) {
        if (c == '\\' && i + 1 < text.size()) {
            ++i;
            return true;
        }
        if (c == '"') st.in_str = false;
        return true;
    }
    if (!st.stack.empty() && st.stack.back().kind == LspLexState::FrameKind::FString) {
        if (c == '\\' && i + 1 < text.size()) {
            ++i;
            return true;
        }
        if (c == '"') {
            st.stack.pop_back();
            return true;
        }
        if ((c == '{' || c == '}') && i + 1 < text.size() && text[i + 1] == c) {
            ++i;
            return true;
        }
        if (c == '{') {
            if (st.stack.size() < LspLexState::kMaxStackDepth) {
                st.stack.push_back({LspLexState::FrameKind::InterpCode, 0});
            }
            return true;
        }
        return true;
    }
    if (c == '/' && i + 1 < text.size()) {
        if (text[i + 1] == '/') {
            st.in_line_comment = true;
            ++i;
            return true;
        }
        if (text[i + 1] == '*') {
            st.block_comment_depth = 1;
            ++i;
            return true;
        }
    }
    if (c == 'f' && i + 1 < text.size() && text[i + 1] == '"' &&
        (i == 0 || !is_lsp_ident_char(text[i - 1]))) {
        if (st.stack.size() < LspLexState::kMaxStackDepth) {
            st.stack.push_back({LspLexState::FrameKind::FString, 0});
        } else {
            st.in_str = true;
        }
        ++i;
        return true;
    }
    if (c == '"') {
        st.in_str = true;
        return true;
    }
    if (!st.stack.empty()) {
        auto& top = st.stack.back();
        if (c == '{') {
            ++top.brace_depth;
            if (brace_pairs) st.interp_open_braces.push_back(i);
        } else if (c == '}') {
            if (top.brace_depth > 0) {
                --top.brace_depth;
                if (brace_pairs && !st.interp_open_braces.empty()) {
                    (*brace_pairs)[st.interp_open_braces.back()] = i;
                    st.interp_open_braces.pop_back();
                }
            } else {
                st.stack.pop_back();
            }
        }
        return true;
    }
    return false;
}

struct LspBraceIndex {
    std::unordered_map<std::size_t, std::size_t> open_to_close;

    explicit LspBraceIndex(const std::string& text) {
        LspLexState st;
        std::vector<std::size_t> open_stack;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (advance_lex_state(text, i, st, &open_to_close)) continue;
            if (text[i] == '{') {
                open_stack.push_back(i);
            } else if (text[i] == '}' && !open_stack.empty()) {
                open_to_close.emplace(open_stack.back(), i);
                open_stack.pop_back();
            }
        }
    }

    std::size_t matching_close(std::size_t open_offset, std::size_t fallback_size) const {
        const auto it = open_to_close.find(open_offset);
        return it != open_to_close.end() ? it->second : fallback_size;
    }
};

std::size_t find_next_uncommented_char(const std::string& text, std::size_t start, char target,
                                       std::size_t max_scan_end = std::string::npos) {
    const std::size_t end = std::min(text.size(), max_scan_end);
    LspLexState st;
    for (std::size_t i = start; i < end; ++i) {
        if (advance_lex_state(text, i, st)) continue;
        if (text[i] == target) return i;
    }
    return std::string::npos;
}

std::size_t find_closure_body_open_brace(const std::string& text, std::size_t after_close_bar,
                                         std::size_t limit) {
    const std::size_t end = std::min(text.size(), limit);
    LspLexState st;
    std::size_t i = after_close_bar;
    while (i < end) {
        if (advance_lex_state(text, i, st)) {
            ++i;
            continue;
        }
        const unsigned char uc = static_cast<unsigned char>(text[i]);
        if (uc == ' ' || uc == '\t' || uc == '\r' || uc == '\n') {
            ++i;
            continue;
        }
        break;
    }
    if (i >= end) return std::string::npos;
    if (text[i] == '{') return i;
    if (text[i] == '-' && i + 1 < end && text[i + 1] == '>') {
        i += 2;
        int paren = 0;
        int bracket = 0;
        int angle = 0;
        while (i < end) {
            if (advance_lex_state(text, i, st)) {
                ++i;
                continue;
            }
            const char c = text[i];
            if (c == '-' && i + 1 < end && text[i + 1] == '>') {
                i += 2;
                continue;
            }
            if (c == '(') { ++paren; ++i; continue; }
            if (c == ')') { if (paren > 0) --paren; ++i; continue; }
            if (c == '[') { ++bracket; ++i; continue; }
            if (c == ']') { if (bracket > 0) --bracket; ++i; continue; }
            if (c == '<') { ++angle; ++i; continue; }
            if (c == '>') { if (angle > 0) --angle; ++i; continue; }
            if (paren == 0 && bracket == 0 && angle == 0) {
                if (c == '{') return i;
                if (c == ';' || c == ',' || c == '}') return std::string::npos;
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_') {
                    const std::size_t ws = i;
                    while (i < end && is_lsp_ident_char(text[i])) ++i;
                    const std::string_view word(text.data() + ws, i - ws);
                    if (word == "if" || word == "match" || word == "while" ||
                        word == "for" || word == "loop") {
                        return std::string::npos;
                    }
                    continue;
                }
            }
            ++i;
        }
        return std::string::npos;
    }
    return std::string::npos;
}

std::size_t find_enclosing_open_brace_before(const std::string& text, std::size_t start, std::size_t limit) {
    if (start >= text.size()) return std::string::npos;
    const std::size_t end = std::min(limit, text.size());
    LspLexState st;
    std::vector<std::size_t> brace_stack;
    for (std::size_t i = start; i < end; ++i) {
        if (advance_lex_state(text, i, st)) continue;
        if (text[i] == '{') {
            brace_stack.push_back(i);
        } else if (text[i] == '}' && !brace_stack.empty()) {
            brace_stack.pop_back();
        }
    }
    return brace_stack.empty() ? std::string::npos : brace_stack.back();
}

std::size_t min_expr_offset(const salus::Expr& expr, const std::string& text,
                              const LineOffsetIndex& line_idx) {
    std::size_t best = text.size();
    if (expr.pos.file == 0) {
        best = std::min(best, line_idx.offset(text, expr.pos.line, expr.pos.column));
    }
    for (const auto& arg : expr.args) {
        best = std::min(best, min_expr_offset(arg, text, line_idx));
    }
    for (const auto& arm : expr.arms) {
        for (const auto& pat : arm.patterns) {
            if (pat.pos.file == 0) {
                best = std::min(best, line_idx.offset(text, pat.pos.line, pat.pos.column));
            }
        }
    }
    return best;
}

std::size_t find_statement_end_offset(const std::string& text, std::size_t st_offset,
                                      std::size_t max_scan_end = std::string::npos,
                                      bool stop_at_arg_sep = false) {
    if (st_offset >= text.size()) return text.size();
    const std::size_t scan_end = std::min(text.size(), max_scan_end);
    int brace_depth = 0;
    int bracket_depth = 0;
    int paren_depth = 0;
    LspLexState st;
    for (std::size_t i = st_offset; i < scan_end; ++i) {
        if (advance_lex_state(text, i, st)) continue;
        const char c = text[i];
        if (c == '{') {
            ++brace_depth;
        } else if (c == '}') {
            if (brace_depth == 0) return i;
            --brace_depth;
        } else if (c == '[') {
            ++bracket_depth;
        } else if (c == ']') {
            if (bracket_depth == 0) {
                if (stop_at_arg_sep && brace_depth == 0 && paren_depth == 0) return i;
            } else {
                --bracket_depth;
            }
        } else if (c == '(') {
            ++paren_depth;
        } else if (c == ')') {
            if (paren_depth == 0) {
                if (stop_at_arg_sep && brace_depth == 0 && bracket_depth == 0) return i;
            } else {
                --paren_depth;
            }
        } else if (brace_depth == 0 && bracket_depth == 0 && paren_depth == 0 &&
                   (c == ';' || (stop_at_arg_sep && c == ','))) {
            return i;
        }
    }
    return scan_end;
}

bool pattern_binds_name(const salus::Pattern& pat, std::string_view name) {
    if (pat.kind == salus::Pattern::Kind::Binding && pat.path == name) return true;
    for (const auto& f : pat.fields) {
        if (pattern_binds_name(f.pattern, name)) return true;
    }
    return false;
}

bool block_shadowed_before_offset(const salus::Expr& blk, const std::string& text,
                                  const LineOffsetIndex& line_idx, const LspBraceIndex& brace_idx,
                                  std::size_t recv_offset, int target_line, std::string_view recv_text);

bool expr_shadows_name_before_offset(const salus::Expr& expr, const std::string& text,
                                     const LineOffsetIndex& line_idx, const LspBraceIndex& brace_idx,
                                     std::size_t recv_offset, int target_line, std::string_view recv_text) {
    if (expr.kind == salus::Expr::Kind::Block && expr.pos.file == 0 && expr.pos.line <= target_line) {
        const std::size_t open_off = line_idx.offset(text, expr.pos.line, expr.pos.column);
        if (open_off < recv_offset && text[open_off] == '{') {
            const std::size_t close_off = brace_idx.matching_close(open_off, text.size());
            if (recv_offset <= close_off) {
                return block_shadowed_before_offset(
                    expr, text, line_idx, brace_idx, recv_offset, target_line, recv_text);
            }
        }
        return false;
    }
    if (expr.kind == salus::Expr::Kind::Closure || expr.kind == salus::Expr::Kind::MoveClosure ||
        expr.kind == salus::Expr::Kind::AsyncMove || expr.closure_invocation) {
        std::size_t open_off = text.size();
        std::size_t close_bar = std::string::npos;
        std::size_t stmt_end = std::string::npos;
        if (expr.task_binder_block) {
            if (expr.task_binder_block->line <= target_line) {
                open_off = line_idx.offset(text, expr.task_binder_block->line, expr.task_binder_block->column);
            }
        } else if (expr.kind == salus::Expr::Kind::AsyncMove && expr.pos.file == 0) {
            if (expr.pos.line > target_line) return false;
            const std::size_t expr_off = line_idx.offset(text, expr.pos.line, expr.pos.column);
            if (expr_off >= recv_offset) return false;
            const std::size_t brace_off = find_next_uncommented_char(text, expr_off, '{', recv_offset);
            if (brace_off != std::string::npos) open_off = brace_off;
        } else if (expr.pos.file == 0) {
            if (expr.pos.line > target_line) return false;
            const std::size_t expr_off = line_idx.offset(text, expr.pos.line, expr.pos.column);
            if (expr_off >= recv_offset) return false;
            const std::size_t first_bar = find_next_uncommented_char(text, expr_off, '|', recv_offset);
            close_bar = (first_bar != std::string::npos)
                            ? find_next_uncommented_char(text, first_bar + 1, '|', recv_offset)
                            : std::string::npos;
            if (close_bar != std::string::npos) {
                const std::size_t scan_lim = std::min(text.size(), recv_offset + 1u);
                const std::size_t brace_off =
                    find_closure_body_open_brace(text, close_bar + 1, scan_lim);
                if (brace_off != std::string::npos) {
                    open_off = brace_off;
                } else {
                    stmt_end = find_statement_end_offset(text, close_bar + 1, scan_lim, true);
                }
            }
        }
        if (open_off < recv_offset && text[open_off] == '{') {
            const std::size_t close_off = brace_idx.matching_close(open_off, text.size());
            if (!(open_off < recv_offset && recv_offset <= close_off)) return false;
            for (const auto& p : expr.params) {
                if (p.name == recv_text) return true;
            }
            if (block_shadowed_before_offset(
                    expr, text, line_idx, brace_idx, recv_offset, target_line, recv_text))
                return true;
            for (const auto& arg : expr.args) {
                if (expr_shadows_name_before_offset(
                        arg, text, line_idx, brace_idx, recv_offset, target_line, recv_text))
                    return true;
            }
            return false;
        }
        if (close_bar != std::string::npos && close_bar < recv_offset &&
            (stmt_end == std::string::npos || recv_offset < stmt_end)) {
            for (const auto& p : expr.params) {
                if (p.name == recv_text) return true;
            }
            if (block_shadowed_before_offset(
                    expr, text, line_idx, brace_idx, recv_offset, target_line, recv_text))
                return true;
            for (const auto& arg : expr.args) {
                if (expr_shadows_name_before_offset(
                        arg, text, line_idx, brace_idx, recv_offset, target_line, recv_text))
                    return true;
            }
        }
        return false;
    }
    for (std::size_t ai = 0; ai < expr.arms.size(); ++ai) {
        const auto& arm = expr.arms[ai];
        bool binds = false;
        std::size_t min_pat_off = text.size();
        for (const auto& pat : arm.patterns) {
            if (pat.pos.file == 0) {
                min_pat_off = std::min(min_pat_off, line_idx.offset(text, pat.pos.line, pat.pos.column));
            }
            if (pattern_binds_name(pat, recv_text)) binds = true;
        }
        if (binds && min_pat_off < recv_offset && arm.value < expr.args.size()) {
            const auto& arm_val = expr.args[arm.value];
            if (arm_val.kind == salus::Expr::Kind::Block && arm_val.pos.file == 0 && arm_val.pos.line <= target_line) {
                const std::size_t open_off = line_idx.offset(text, arm_val.pos.line, arm_val.pos.column);
                if (open_off < text.size() && text[open_off] == '{') {
                    const std::size_t close_off = brace_idx.matching_close(open_off, text.size());
                    if (open_off < recv_offset && recv_offset <= close_off) return true;
                }
            } else if (arm_val.pos.file == 0) {
                const std::size_t val_off = min_expr_offset(arm_val, text, line_idx);
                std::size_t end_off = text.size();
                if (ai + 1 < expr.arms.size() && !expr.arms[ai + 1].patterns.empty() &&
                    expr.arms[ai + 1].patterns.front().pos.file == 0) {
                    const auto& np = expr.arms[ai + 1].patterns.front().pos;
                    end_off = line_idx.offset(text, np.line, np.column);
                } else if (expr.pos.file == 0) {
                    const std::size_t m_off = line_idx.offset(text, expr.pos.line, expr.pos.column);
                    std::size_t open_off = std::string::npos;
                    if (!expr.arms.empty() && !expr.arms.front().patterns.empty() &&
                        expr.arms.front().patterns.front().pos.file == 0) {
                        const auto& fp = expr.arms.front().patterns.front().pos;
                        const std::size_t first_pat_off = line_idx.offset(text, fp.line, fp.column);
                        if (m_off <= first_pat_off) {
                            open_off = find_enclosing_open_brace_before(text, m_off, first_pat_off);
                        }
                    }
                    if (open_off == std::string::npos) open_off = find_next_uncommented_char(text, m_off, '{', recv_offset);
                    if (open_off != std::string::npos) end_off = brace_idx.matching_close(open_off, text.size());
                }
                if (val_off <= recv_offset && recv_offset < end_off) return true;
            }
            if (arm.guard && *arm.guard < expr.args.size()) {
                const auto& g = expr.args[*arm.guard];
                const std::size_t g_off = min_expr_offset(g, text, line_idx);
                const std::size_t v_off = min_expr_offset(arm_val, text, line_idx);
                if (g_off < v_off && g_off <= recv_offset && recv_offset < v_off) return true;
            }
        }
    }
    for (const auto& arg : expr.args) {
        if (expr_shadows_name_before_offset(
                arg, text, line_idx, brace_idx, recv_offset, target_line, recv_text))
            return true;
    }
    return false;
}

std::size_t find_fn_body_open_brace(const std::string& text, std::size_t fn_off, std::size_t limit) {
    const std::size_t end = std::min(text.size(), limit);
    LspLexState st;
    int paren = 0;
    int bracket = 0;
    for (std::size_t i = fn_off; i < end; ++i) {
        if (advance_lex_state(text, i, st)) continue;
        const char c = text[i];
        if (c == '(') { ++paren; continue; }
        if (c == ')') { if (paren > 0) --paren; continue; }
        if (c == '[') { ++bracket; continue; }
        if (c == ']') { if (bracket > 0) --bracket; continue; }
        if (paren == 0 && bracket == 0) {
            if (c == '{') return i;
            if (c == ';' || c == '}') return std::string::npos;
        }
    }
    return std::string::npos;
}

bool block_shadowed_before_offset(const salus::Expr& blk, const std::string& text,
                                  const LineOffsetIndex& line_idx, const LspBraceIndex& brace_idx,
                                  std::size_t recv_offset, int target_line, std::string_view recv_text) {
    for (const auto& bst : blk.body) {
        if (bst.function && bst.function->pos.file == 0) {
            const std::size_t fn_off =
                line_idx.offset(text, bst.function->pos.line, bst.function->pos.column);
            if (fn_off < recv_offset) {
                const std::size_t fn_open =
                    find_fn_body_open_brace(text, fn_off, std::min(text.size(), recv_offset + 1u));
                if (fn_open != std::string::npos && fn_open < recv_offset && text[fn_open] == '{') {
                    const std::size_t fn_close = brace_idx.matching_close(fn_open, text.size());
                    if (recv_offset <= fn_close) {
                        return true;
                    }
                    if (bst.function->name == recv_text && fn_close < recv_offset) {
                        return true;
                    }
                } else if (bst.function->name == recv_text &&
                           find_statement_end_offset(text, fn_off, recv_offset) < recv_offset) {
                    return true;
                }
            }
        }
        if (bst.kind == salus::Statement::Kind::Let || bst.kind == salus::Statement::Kind::LetElse) {
            bool binds_recv = (bst.name == recv_text);
            if (!binds_recv) {
                for (const auto& pat : bst.patterns) {
                    if (pattern_binds_name(pat, recv_text)) {
                        binds_recv = true;
                        break;
                    }
                }
            }
            if (binds_recv) {
                const std::size_t st_off =
                    bst.pos.file == 0 ? line_idx.offset(text, bst.pos.line, bst.pos.column) : text.size();
                if (st_off < recv_offset &&
                    find_statement_end_offset(text, st_off, recv_offset) < recv_offset) {
                    return true;
                }
            }
        }
        for (const auto& val : bst.values) {
            if (expr_shadows_name_before_offset(
                    val, text, line_idx, brace_idx, recv_offset, target_line, recv_text))
                return true;
        }
    }
    return false;
}

enum class TaskScopeBinderState { Unparsed, ConfirmedAbsent, Active, Shadowed };

TaskScopeBinderState classify_enclosing_task_scope_binder(
    const salus::Program& prog, const std::string& text, std::size_t recv_offset,
    int target_line, std::string_view recv_text, bool parse_was_clean = false) {
    const LineOffsetIndex line_idx(text);
    const LspBraceIndex brace_idx(text);
    const salus::Function* enclosing = nullptr;
    std::size_t enclosing_off = 0;
    for (const auto& fn : prog.functions) {
        if (fn.pos.file == 0 && fn.pos.line <= target_line) {
            const std::size_t fn_off = line_idx.offset(text, fn.pos.line, fn.pos.column);
            if (fn_off <= recv_offset && (!enclosing || fn_off >= enclosing_off)) {
                enclosing = &fn;
                enclosing_off = fn_off;
            }
        }
    }
    if (!enclosing) {
        return parse_was_clean ? TaskScopeBinderState::ConfirmedAbsent : TaskScopeBinderState::Unparsed;
    }
    std::size_t best_open = 0;
    bool has_best = false;
    bool saw_enclosing_other_scope = false;
    TaskScopeBinderState best_state = TaskScopeBinderState::Unparsed;
    std::function<void(const salus::Function&)> visit_fn_body;
    const auto visit_expr = [&](const auto& self, const salus::Expr& expr) -> void {
        if (expr.kind == salus::Expr::Kind::Scope || expr.kind == salus::Expr::Kind::Timeout) {
            const std::size_t bidx = expr.kind == salus::Expr::Kind::Scope ? 0u : 1u;
            if (bidx < expr.args.size()) {
                const auto& blk = expr.args[bidx];
                if (blk.kind == salus::Expr::Kind::Block && blk.pos.file == 0 && blk.pos.line <= target_line) {
                    const std::size_t open_off = line_idx.offset(text, blk.pos.line, blk.pos.column);
                    if (open_off < recv_offset && text[open_off] == '{') {
                        const std::size_t close_off = brace_idx.matching_close(open_off, text.size());
                        if (recv_offset <= close_off) {
                            if (expr.text == recv_text) {
                                if (!has_best || open_off >= best_open) {
                                    has_best = true;
                                    best_open = open_off;
                                    best_state = block_shadowed_before_offset(
                                                     blk, text, line_idx, brace_idx,
                                                     recv_offset, target_line, recv_text)
                                        ? TaskScopeBinderState::Shadowed
                                        : TaskScopeBinderState::Active;
                                }
                            } else {
                                saw_enclosing_other_scope = true;
                            }
                        }
                    }
                }
            }
        }
        for (const auto& arg : expr.args) self(self, arg);
        for (const auto& st : expr.body) {
            for (const auto& val : st.values) self(self, val);
            if (st.function) visit_fn_body(*st.function);
        }
    };
    visit_fn_body = [&](const salus::Function& f) -> void {
        for (const auto& st : f.body) {
            for (const auto& val : st.values) visit_expr(visit_expr, val);
            if (st.function) visit_fn_body(*st.function);
        }
    };
    visit_fn_body(*enclosing);
    if (has_best) return best_state;
    return (parse_was_clean || saw_enclosing_other_scope)
        ? TaskScopeBinderState::ConfirmedAbsent
        : TaskScopeBinderState::Unparsed;
}

std::vector<std::string> build_dot_shadow_variants(
    const std::string& text, std::int64_t line_idx, std::size_t dot_col, std::size_t erase_end_col) {
    std::size_t line_start = 0;
    std::int64_t cur = 0;
    while (cur < line_idx && line_start < text.size()) {
        const auto nl = text.find('\n', line_start);
        if (nl == std::string::npos) return {};
        line_start = nl + 1;
        ++cur;
    }
    if (cur != line_idx) return {};
    const auto nl = text.find('\n', line_start);
    std::size_t line_end = nl == std::string::npos ? text.size() : nl;
    if (line_end > line_start && text[line_end - 1] == '\r') --line_end;
    const std::size_t abs_dot = std::min(line_start + dot_col, line_end);
    const std::size_t abs_end = std::max(abs_dot, std::min(line_start + erase_end_col, line_end));

    int open_parens = 0;
    bool in_str = false;
    for (std::size_t i = line_start; i < abs_dot; ++i) {
        if (in_str) {
            if (text[i] == '\\' && i + 1 < abs_dot) {
                ++i;
                continue;
            }
            if (text[i] == '"') in_str = false;
        } else if (text[i] == '"') {
            in_str = true;
        } else if (text[i] == '(') {
            ++open_parens;
        } else if (text[i] == ')' && open_parens > 0) {
            --open_parens;
        }
    }

    auto replace_slice = [&](std::string_view mid) {
        std::string s = text;
        s.replace(abs_dot, abs_end - abs_dot, mid);
        return s;
    };

    std::vector<std::string> variants;
    variants.push_back(replace_slice(""));
    std::string suffix_semi(static_cast<std::size_t>(open_parens), ')');
    suffix_semi.push_back(';');
    variants.push_back(replace_slice(suffix_semi));
    if (open_parens > 0) variants.push_back(replace_slice(std::string(static_cast<std::size_t>(open_parens), ')')));
    return variants;
}

inline std::string_view trim_completion_view(std::string_view s) {
    while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
    while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
    return s;
}

inline std::string compact_type_spelling(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    auto is_ident = [](char ch) {
        const unsigned char u = static_cast<unsigned char>(ch);
        return std::isalnum(u) || ch == '_';
    };
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (!std::isspace(static_cast<unsigned char>(raw[i]))) {
            out.push_back(raw[i]);
            continue;
        }
        if (!out.empty() && is_ident(out.back())) {
            std::size_t j = i;
            while (j < raw.size() && std::isspace(static_cast<unsigned char>(raw[j]))) ++j;
            if (j < raw.size() && is_ident(raw[j])) out.push_back(' ');
            i = j - 1;
        }
    }
    return out;
}

inline std::string stripped_receiver_spelling(const salus::Function& fn) {
    std::string_view s;
    if (!fn.params.empty()) s = trim_completion_view(fn.params.front().type.name);
    if (s.starts_with("&mut ")) s = trim_completion_view(s.substr(5));
    else if (s.starts_with('&')) s = trim_completion_view(s.substr(1));
    if (s.empty()) {
        s = fn.associated_receiver_type.empty() ? std::string_view(fn.associated_type)
                                                : std::string_view(fn.associated_receiver_type);
    }
    return std::string(trim_completion_view(s));
}

inline std::string resolve_impl_result_spelling(const salus::Function& fn, const salus::ImplDecl* impl_decl) {
    const std::string_view res = trim_completion_view(fn.result.name);
    if (res == "Self") return stripped_receiver_spelling(fn);
    if (res.starts_with("Self::") && impl_decl) {
        const std::string_view assoc = trim_completion_view(res.substr(6));
        for (const auto& [fname, tref] : impl_decl->associated_types) {
            if (fname.name == assoc) {
                const std::string_view bound = trim_completion_view(tref.name);
                if (bound == "Self") return stripped_receiver_spelling(fn);
                return std::string(bound);
            }
        }
    }
    return std::string(res);
}

inline std::size_t find_top_level_semicolon(std::string_view text) {
    int angle = 0;
    int bracket = 0;
    int paren = 0;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (ch == '<') ++angle;
        else if (ch == '>' && !(i > 0 && text[i - 1] == '-') && angle > 0) --angle;
        else if (ch == '[') ++bracket;
        else if (ch == ']' && bracket > 0) --bracket;
        else if (ch == '(') ++paren;
        else if (ch == ')' && paren > 0) --paren;
        else if (ch == ';' && angle == 0 && bracket == 0 && paren == 0) return i;
    }
    return std::string_view::npos;
}

inline std::vector<std::string_view> split_top_level_type_args(std::string_view type_text) {
    std::vector<std::string_view> out;
    const std::size_t lt = type_text.find('<');
    if (lt == std::string_view::npos) return out;
    std::size_t gt = std::string_view::npos;
    int angle = 0;
    int bracket = 0;
    int paren = 0;
    for (std::size_t i = lt; i < type_text.size(); ++i) {
        const char ch = type_text[i];
        if (ch == '<') ++angle;
        else if (ch == '>' && !(i > 0 && type_text[i - 1] == '-') && angle > 0) {
            --angle;
            if (angle == 0 && bracket == 0 && paren == 0) {
                gt = i;
                break;
            }
        } else if (ch == '[') ++bracket;
        else if (ch == ']' && bracket > 0) --bracket;
        else if (ch == '(') ++paren;
        else if (ch == ')' && paren > 0) --paren;
    }
    if (gt == std::string_view::npos || gt <= lt + 1) return out;
    const std::string_view inner = type_text.substr(lt + 1, gt - lt - 1);
    angle = 0;
    bracket = 0;
    paren = 0;
    std::size_t start = 0;
    for (std::size_t i = 0; i < inner.size(); ++i) {
        const char ch = inner[i];
        if (ch == '<') ++angle;
        else if (ch == '>' && !(i > 0 && inner[i - 1] == '-') && angle > 0) --angle;
        else if (ch == '[') ++bracket;
        else if (ch == ']' && bracket > 0) --bracket;
        else if (ch == '(') ++paren;
        else if (ch == ')' && paren > 0) --paren;
        else if (ch == ',' && angle == 0 && bracket == 0 && paren == 0) {
            out.push_back(trim_completion_view(inner.substr(start, i - start)));
            start = i + 1;
        }
    }
    out.push_back(trim_completion_view(inner.substr(start)));
    return out;
}

inline bool extract_type_param_bindings(std::string_view pattern, std::string_view concrete,
                                        const std::unordered_set<std::string>& type_params,
                                        std::unordered_map<std::string, std::string>& out, int depth = 0) {
    if (depth > 8) return false;
    pattern = trim_completion_view(pattern);
    concrete = trim_completion_view(concrete);
    if (pattern.empty() || concrete.empty()) return false;
    if (type_params.contains(std::string(pattern))) {
        if (const auto it = out.find(std::string(pattern)); it != out.end()) {
            return it->second == concrete;
        }
        out.emplace(std::string(pattern), std::string(concrete));
        return true;
    }
    if (pattern == concrete) return true;
    const std::size_t plt = pattern.find('<');
    const std::size_t clt = concrete.find('<');
    if (plt != std::string_view::npos && clt != std::string_view::npos &&
        pattern.ends_with('>') && concrete.ends_with('>')) {
        if (trim_completion_view(pattern.substr(0, plt)) != trim_completion_view(concrete.substr(0, clt))) {
            return false;
        }
        const auto pargs = split_top_level_type_args(pattern);
        const auto cargs = split_top_level_type_args(concrete);
        if (pargs.size() != cargs.size() || pargs.empty()) return false;
        for (std::size_t i = 0; i < pargs.size(); ++i) {
            if (!extract_type_param_bindings(pargs[i], cargs[i], type_params, out, depth + 1)) {
                return false;
            }
        }
        return true;
    }
    if (pattern.starts_with('[') && pattern.ends_with(']') && concrete.starts_with('[') &&
        concrete.ends_with(']')) {
        const std::string_view pi = pattern.substr(1, pattern.size() - 2);
        const std::string_view ci = concrete.substr(1, concrete.size() - 2);
        const std::size_t ps = find_top_level_semicolon(pi);
        const std::size_t cs = find_top_level_semicolon(ci);
        if (ps == std::string_view::npos && cs == std::string_view::npos) {
            return extract_type_param_bindings(pi, ci, type_params, out, depth + 1);
        }
        if (ps != std::string_view::npos && cs != std::string_view::npos) {
            if (trim_completion_view(pi.substr(ps + 1)) != trim_completion_view(ci.substr(cs + 1))) return false;
            return extract_type_param_bindings(pi.substr(0, ps), ci.substr(0, cs), type_params, out, depth + 1);
        }
    }
    return false;
}

inline std::string substitute_type_params(std::string_view type_text,
                                          const std::unordered_map<std::string, std::string>& subst) {
    auto is_ident = [](char ch) {
        const unsigned char u = static_cast<unsigned char>(ch);
        return std::isalnum(u) || ch == '_';
    };
    std::string out;
    out.reserve(type_text.size());
    for (std::size_t i = 0; i < type_text.size();) {
        if (!is_ident(type_text[i])) {
            out.push_back(type_text[i++]);
            continue;
        }
        const std::size_t start = i;
        while (i < type_text.size() && is_ident(type_text[i])) ++i;
        const std::string_view tok = type_text.substr(start, i - start);
        const bool preceded_by_scope = start >= 2 && type_text[start - 1] == ':' && type_text[start - 2] == ':';
        if (!preceded_by_scope) {
            if (const auto it = subst.find(std::string(tok)); it != subst.end()) {
                out += it->second;
                continue;
            }
        }
        out.append(tok);
    }
    return out;
}

inline bool matches_generic_clone_return(const salus::Function& fn, const salus::ImplDecl* impl_decl,
                                         std::string_view concrete_target, std::string_view unqual_target = {}) {
    const std::string recv_spelling = compact_type_spelling(stripped_receiver_spelling(fn));
    const std::string resolved_ret = compact_type_spelling(resolve_impl_result_spelling(fn, impl_decl));
    std::unordered_set<std::string> tp_names;
    for (const auto& tp : fn.all_type_parameters()) {
        tp_names.insert(tp.name);
    }
    std::unordered_map<std::string, std::string> subst;
    bool unified = extract_type_param_bindings(recv_spelling, concrete_target, tp_names, subst);
    if (!unified && !unqual_target.empty()) {
        subst.clear();
        unified = extract_type_param_bindings(recv_spelling, unqual_target, tp_names, subst);
    }
    if (!unified) return false;
    const std::string sub_ret = compact_type_spelling(substitute_type_params(resolved_ret, subst));
    return sub_ret == concrete_target || (!unqual_target.empty() && sub_ret == unqual_target);
}

inline bool fn_has_obvious_phi_impurity(const salus::Function& fn, const salus::Program& prog,
                                        const salus::detail::Analysis* analysis = nullptr) {
    std::unordered_map<const salus::Function*, int> min_depth;
    struct LexicalScope {
        std::unordered_map<std::string, const salus::Function*> fns;
        std::unordered_map<std::string, std::string_view> var_types;
    };
    struct ResolvedTypeName {
        std::string_view base{};
        std::uint32_t file = 0;
    };
    auto strip_call_generics = [](std::string_view text) -> std::string {
        std::string out;
        out.reserve(text.size());
        int angle = 0;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '<') {
                if (out.ends_with("::")) out.resize(out.size() - 2);
                ++angle;
                continue;
            }
            if (text[i] == '>' && angle > 0) {
                --angle;
                continue;
            }
            if (angle == 0) out.push_back(text[i]);
        }
        return out;
    };
    auto short_method_name = [](const salus::Function& f) -> std::string_view {
        const auto sep = f.name.rfind("::");
        return sep == std::string::npos ? std::string_view(f.name) : std::string_view(f.name).substr(sep + 2);
    };
    auto is_cell_like_type = [](std::string_view base) {
        return base == "Cell" || base == "MutexGuard" || base == "RwLockWriteGuard" || base == "Phi";
    };
    auto base_type_of_annotation = [](std::string_view raw) -> std::string_view {
        std::string_view s = trim_completion_view(raw);
        if (s.starts_with("&mut ")) s = trim_completion_view(s.substr(5));
        else if (s.starts_with('&')) s = trim_completion_view(s.substr(1));
        const std::size_t lt = s.find('<');
        if (lt != std::string_view::npos) s = trim_completion_view(s.substr(0, lt));
        return s;
    };
    auto erase_pattern_bindings = [](const auto& self_pat, LexicalScope& scope, const salus::Pattern& pat) -> void {
        if (pat.kind == salus::Pattern::Kind::Binding && !pat.path.empty()) {
            scope.var_types.erase(pat.path);
        }
        for (const salus::PatternField& pf : pat.fields) {
            self_pat(self_pat, scope, pf.pattern);
        }
    };
    auto apply_stmt_binding = [&](LexicalScope& scope, const salus::Statement& st) {
        if (st.kind == salus::Statement::Kind::LocalFunction && st.function) {
            scope.fns.insert_or_assign(st.function->name, st.function.get());
        } else if (st.kind == salus::Statement::Kind::Let || st.kind == salus::Statement::Kind::LetElse) {
            if (!st.name.empty()) {
                if (!st.annotation.name.empty()) {
                    scope.var_types.insert_or_assign(st.name, base_type_of_annotation(st.annotation.name));
                } else {
                    scope.var_types.erase(st.name);
                }
            }
            if (st.annotation.name.empty()) {
                for (const salus::Pattern& pat : st.patterns) {
                    erase_pattern_bindings(erase_pattern_bindings, scope, pat);
                }
            }
        }
    };
    auto resolve_module_alias = [&](std::uint32_t from_file, std::string_view alias) -> std::optional<std::uint32_t> {
        if (from_file >= prog.modules.size()) return std::nullopt;
        const auto& mod = prog.modules[from_file];
        const std::string key(alias);
        if (const auto it = mod.imports.find(key); it != mod.imports.end()) return it->second;
        if (const auto it = mod.selections.find(key);
            it != mod.selections.end() && it->second.kind == salus::LinkedExport::Kind::Module) {
            return it->second.owner;
        }
        if (const auto it = mod.reexports.find(key);
            it != mod.reexports.end() && it->second.kind == salus::LinkedExport::Kind::Module) {
            return it->second.owner;
        }
        return std::nullopt;
    };
    auto resolve_type_in_file = [&](std::string_view type_text, std::uint32_t context_file) -> ResolvedTypeName {
        const std::string_view base = base_type_of_annotation(type_text);
        if (base.empty()) return {};
        const auto sep = base.find("::");
        if (sep != std::string_view::npos) {
            const std::string_view mod_alias = base.substr(0, sep);
            const std::string_view type_name = base.substr(sep + 2);
            if (const auto target_file = resolve_module_alias(context_file, mod_alias)) {
                if (*target_file < prog.modules.size()) {
                    const auto& target_mod = prog.modules[*target_file];
                    if (const auto rit = target_mod.reexports.find(std::string(type_name));
                        rit != target_mod.reexports.end() && rit->second.kind == salus::LinkedExport::Kind::Type) {
                        return {std::string_view(rit->second.member), rit->second.owner};
                    }
                }
                return {type_name, *target_file};
            }
            return {base, context_file};
        }
        if (context_file < prog.modules.size()) {
            const auto& mod = prog.modules[context_file];
            if (const auto sit = mod.selections.find(std::string(base));
                sit != mod.selections.end() && sit->second.kind == salus::LinkedExport::Kind::Type) {
                return {std::string_view(sit->second.member), sit->second.owner};
            }
            if (const auto rit = mod.reexports.find(std::string(base));
                rit != mod.reexports.end() && rit->second.kind == salus::LinkedExport::Kind::Type) {
                return {std::string_view(rit->second.member), rit->second.owner};
            }
        }
        return {base, context_file};
    };
    auto find_structure_decl = [&](const ResolvedTypeName& ty, std::uint32_t fallback_file) -> const salus::Structure* {
        if (ty.base.empty()) return nullptr;
        for (const auto& s : prog.structures) {
            if (s.pos.file == ty.file && s.name == ty.base) return &s;
        }
        if (ty.file != fallback_file) {
            for (const auto& s : prog.structures) {
                if (s.pos.file == fallback_file && s.name == ty.base) return &s;
            }
        }
        return nullptr;
    };
    auto resolve_expr_base_type = [&](const auto& self_expr_ty, const salus::Expr& expr, const LexicalScope& scope,
                                      const salus::Function& cur_fn, int expr_depth) -> ResolvedTypeName {
        using K = salus::Expr::Kind;
        if (expr_depth > 8) return {};
        if (expr.kind == K::Name) {
            if (expr.text == "self" && !cur_fn.associated_type.empty()) {
                return resolve_type_in_file(cur_fn.associated_type, cur_fn.pos.file);
            }
            if (const auto vit = scope.var_types.find(expr.text); vit != scope.var_types.end()) {
                return resolve_type_in_file(vit->second, cur_fn.pos.file);
            }
            return {};
        }
        if (expr.kind == K::Construct && !expr.text.empty()) {
            return resolve_type_in_file(expr.text, cur_fn.pos.file);
        }
        if (expr.kind == K::Field && !expr.args.empty()) {
            const ResolvedTypeName owner = self_expr_ty(self_expr_ty, expr.args.front(), scope, cur_fn, expr_depth + 1);
            const salus::Structure* st = find_structure_decl(owner, cur_fn.pos.file);
            if (!st) return {};
            for (const auto& field : st->fields) {
                if (field.name == expr.text && !field.type.name.empty()) {
                    return resolve_type_in_file(field.type.name, st->pos.file);
                }
            }
        }
        return {};
    };

    auto check_fn = [&](const auto& self_fn, const salus::Function& cur_fn, int depth,
                        const std::unordered_map<std::string, const salus::Function*>* parent_fns = nullptr) -> bool {
        if (depth > 16) return false;
        if (const auto it = min_depth.find(&cur_fn); it != min_depth.end() && it->second <= depth) return false;
        min_depth[&cur_fn] = depth;
        if (analysis && analysis->phi_impure_functions.contains(&cur_fn)) return true;

        LexicalScope root_scope;
        if (parent_fns) root_scope.fns = *parent_fns;
        for (const auto& p : cur_fn.params) {
            if (!p.type.name.empty()) root_scope.var_types.insert_or_assign(p.name, base_type_of_annotation(p.type.name));
        }

        auto resolve_call_targets = [&](std::string_view call_text, const LexicalScope& scope) {
            std::vector<const salus::Function*> out;
            if (const auto lit = scope.fns.find(std::string(call_text)); lit != scope.fns.end()) {
                out.push_back(lit->second);
                return out;
            }
            const std::string canon = strip_call_generics(call_text);
            const auto sep = canon.find("::");
            const bool has_modules = cur_fn.pos.file < prog.modules.size();
            if (sep == std::string::npos) {
                for (const auto& cand : prog.functions) {
                    if (cand.pos.file == cur_fn.pos.file && (cand.name == call_text || cand.name == canon)) {
                        out.push_back(&cand);
                    }
                }
                if (has_modules) {
                    const auto& cur_mod = prog.modules[cur_fn.pos.file];
                    auto add_export_target = [&](const salus::LinkedExport& exp) {
                        if (exp.kind != salus::LinkedExport::Kind::Function) return;
                        for (const auto& cand : prog.functions) {
                            if (cand.pos.file == exp.owner && cand.name == exp.member) out.push_back(&cand);
                        }
                    };
                    if (const auto sit = cur_mod.selections.find(canon); sit != cur_mod.selections.end()) {
                        add_export_target(sit->second);
                    } else if (const auto rit = cur_mod.reexports.find(canon); rit != cur_mod.reexports.end()) {
                        add_export_target(rit->second);
                    }
                }
                return out;
            }
            const std::string_view mod_or_type = std::string_view(canon).substr(0, sep);
            const std::string_view mod_fn_suffix = std::string_view(canon).substr(sep + 2);
            if (has_modules) {
                if (const auto target_file = resolve_module_alias(cur_fn.pos.file, mod_or_type)) {
                    const auto sub_sep = mod_fn_suffix.find("::");
                    if (sub_sep != std::string::npos) {
                        const std::string_view type_part = mod_fn_suffix.substr(0, sub_sep);
                        const std::string_view method_part = mod_fn_suffix.substr(sub_sep + 2);
                        ResolvedTypeName ty{type_part, *target_file};
                        if (*target_file < prog.modules.size()) {
                            const auto& tmod = prog.modules[*target_file];
                            if (const auto rit = tmod.reexports.find(std::string(type_part));
                                rit != tmod.reexports.end() && rit->second.kind == salus::LinkedExport::Kind::Type) {
                                ty = {std::string_view(rit->second.member), rit->second.owner};
                            }
                        }
                        for (const auto& cand : prog.functions) {
                            if (cand.pos.file == ty.file && cand.exported && !cand.associated_type.empty() &&
                                cand.associated_type == ty.base && short_method_name(cand) == method_part) {
                                out.push_back(&cand);
                            }
                        }
                        return out;
                    }
                    std::uint32_t owner_file = *target_file;
                    std::string_view fn_name = mod_fn_suffix;
                    if (*target_file < prog.modules.size()) {
                        const auto& tmod = prog.modules[*target_file];
                        if (const auto rit = tmod.reexports.find(std::string(mod_fn_suffix));
                            rit != tmod.reexports.end() &&
                            rit->second.kind == salus::LinkedExport::Kind::Function) {
                            owner_file = rit->second.owner;
                            fn_name = rit->second.member;
                        }
                    }
                    for (const auto& cand : prog.functions) {
                        if (cand.pos.file == owner_file && cand.exported && cand.name == fn_name) {
                            out.push_back(&cand);
                        }
                    }
                    return out;
                }
            }
            const ResolvedTypeName type_target = resolve_type_in_file(mod_or_type, cur_fn.pos.file);
            for (const auto& cand : prog.functions) {
                if (cand.pos.file != type_target.file) continue;
                if (type_target.file != cur_fn.pos.file && !cand.exported) continue;
                if (cand.name == call_text || cand.name == canon ||
                    (!cand.associated_type.empty() && cand.associated_type == type_target.base &&
                     short_method_name(cand) == mod_fn_suffix)) {
                    out.push_back(&cand);
                }
            }
            return out;
        };

        auto expr_impure = [&](const auto& self_expr, const auto& walk_blk, const salus::Expr& e,
                               const LexicalScope& scope) -> bool {
            using K = salus::Expr::Kind;
            if (e.is_unsafe || e.closure_async || e.kind == K::Await || e.kind == K::AsyncMove ||
                e.kind == K::Scope || e.kind == K::Timeout) {
                return true;
            }
            if (e.kind == K::Call) {
                if (e.text == "assert" || e.text.starts_with("io::") || e.text.starts_with("log::") ||
                    e.text.starts_with("trace::") || e.text.starts_with("task::") || e.text.starts_with("dev::")) {
                    return true;
                }
                for (const auto& ext : prog.extern_functions) {
                    if (ext.name == e.text) return true;
                }
                for (const salus::Function* callee : resolve_call_targets(e.text, scope)) {
                    if (callee && self_fn(self_fn, *callee, depth + 1, &scope.fns)) return true;
                }
            }
            if (e.kind == K::Method) {
                if (e.text == "reveal") return true;
                const ResolvedTypeName recv = e.args.empty()
                    ? ResolvedTypeName{}
                    : resolve_expr_base_type(resolve_expr_base_type, e.args.front(), scope, cur_fn, 0);
                bool resolved_method = false;
                if (!recv.base.empty() && !is_cell_like_type(recv.base)) {
                    for (const auto& cand : prog.functions) {
                        if (!cand.has_receiver() || cand.associated_type != recv.base) continue;
                        if (cand.pos.file != recv.file && cand.pos.file != cur_fn.pos.file && !cand.exported) continue;
                        if (short_method_name(cand) != e.text) continue;
                        resolved_method = true;
                        if (self_fn(self_fn, cand, depth + 1, nullptr)) return true;
                    }
                }
                if ((e.text == "set" || e.text == "replace") && !resolved_method) return true;
            }
            if (!e.arms.empty() && !e.args.empty()) {
                std::vector<bool> handled(e.args.size(), false);
                handled[0] = true;
                if (self_expr(self_expr, walk_blk, e.args[0], scope)) return true;
                for (const salus::MatchArm& arm : e.arms) {
                    LexicalScope arm_scope = scope;
                    for (const salus::Pattern& pat : arm.patterns) {
                        erase_pattern_bindings(erase_pattern_bindings, arm_scope, pat);
                    }
                    if (arm.guard && *arm.guard < e.args.size()) {
                        handled[*arm.guard] = true;
                        if (self_expr(self_expr, walk_blk, e.args[*arm.guard], arm_scope)) return true;
                    }
                    if (arm.value < e.args.size()) {
                        handled[arm.value] = true;
                        if (self_expr(self_expr, walk_blk, e.args[arm.value], arm_scope)) return true;
                    }
                }
                for (std::size_t ai = 0; ai < e.args.size(); ++ai) {
                    if (!handled[ai] && self_expr(self_expr, walk_blk, e.args[ai], scope)) return true;
                }
            } else {
                for (const salus::Expr& arg : e.args) {
                    if (self_expr(self_expr, walk_blk, arg, scope)) return true;
                }
            }
            if (!e.body.empty()) {
                LexicalScope block_scope = scope;
                for (const salus::Parameter& cp : e.params) {
                    if (!cp.name.empty()) {
                        if (!cp.type.name.empty()) {
                            block_scope.var_types.insert_or_assign(cp.name, base_type_of_annotation(cp.type.name));
                        } else {
                            block_scope.var_types.erase(cp.name);
                        }
                    }
                }
                if (walk_blk(walk_blk, e.body, std::move(block_scope))) return true;
            }
            return false;
        };

        auto walk_block = [&](const auto& self_blk, const std::vector<salus::Statement>& stmts,
                              LexicalScope scope) -> bool {
            for (const salus::Statement& st : stmts) {
                if (st.kind == salus::Statement::Kind::LocalFunction && st.function) {
                    scope.fns.insert_or_assign(st.function->name, st.function.get());
                }
            }
            for (const salus::Statement& st : stmts) {
                for (const salus::Expr& v : st.values) {
                    if (expr_impure(expr_impure, self_blk, v, scope)) return true;
                }
                apply_stmt_binding(scope, st);
            }
            return false;
        };

        return walk_block(walk_block, cur_fn.body, std::move(root_scope));
    };
    return check_fn(check_fn, fn, 0);
}

inline bool is_owned_completion_type(const salus::detail::Type& type) {
    using salus::detail::Kind;
    const salus::detail::Type* cur = &type;
    while (cur->kind == Kind::Array && cur->element) cur = cur->element.get();
    return cur->owned_text || cur->kind == Kind::Phi || cur->kind == Kind::PatientId ||
           cur->kind == Kind::Struct || cur->kind == Kind::Cell ||
           cur->kind == Kind::Closure || cur->kind == Kind::Bytes ||
           cur->kind == Kind::TcpListener || cur->kind == Kind::TcpStream ||
           cur->kind == Kind::Terminal || cur->kind == Kind::StrMap;
}

inline bool is_cloneable_completion_type(const salus::detail::Type& type, const salus::Program& prog,
                                         const salus::detail::Analysis& analysis, bool phi_context = false,
                                         int depth = 0) {
    using salus::detail::Kind;
    using salus::detail::StructInfo;
    if (depth > 8) return false;
    if (type.kind == Kind::PatientId) return true;
    if (type.kind == Kind::Phi) {
        return !type.element || is_cloneable_completion_type(*type.element, prog, analysis, true, depth + 1);
    }
    if (!is_owned_completion_type(type) || type.owned_text) return true;
    if (type.kind == Kind::Struct && type.structure) {
        const StructInfo* st = type.structure;
        if (st->arc) return true;
        if (st->vector_element) {
            return is_cloneable_completion_type(*st->vector_element, prog, analysis, phi_context, depth + 1);
        }
        if (st->optional && !st->variants.empty() && !st->variants.front().fields.empty()) {
            return is_cloneable_completion_type(st->variants.front().fields.front(), prog, analysis, phi_context,
                                                 depth + 1);
        }
        const std::string target_id = salus::detail::type_identity(type);
        auto clone_candidate_eligible = [&](const salus::Function* fn) -> bool {
            if (!fn || !fn->has_receiver() || !fn->borrowed_receiver() || fn->mutable_receiver() ||
                fn->params.size() != 1 || fn->is_async ||
                !(fn->name == "clone" || fn->name.ends_with("::clone"))) {
                return false;
            }
            const bool is_concept_impl = analysis.concept_impl_methods.contains(fn);
            if (st->decl) {
                if (st->decl->pos.file != 0 && (!st->decl->exported || (!fn->exported && !is_concept_impl))) {
                    return false;
                }
                if (st->decl->pos.file == 0 && fn->pos.file != 0 && !fn->exported && !is_concept_impl) {
                    return false;
                }
            }
            if (fn->type_parameter) {
                if (!fn->uses_receiver_type_parameter) return false;
                const auto impl_it = analysis.impl_method_decl.find(fn);
                const salus::ImplDecl* impl_decl =
                    impl_it == analysis.impl_method_decl.end() ? nullptr : impl_it->second;
                auto failed_instance_matches_struct = [&](const salus::detail::MethodInstance& inst) -> bool {
                    if (!inst.failed) return false;
                    const auto args = st->all_type_arguments();
                    if (args.empty()) return false;
                    if (!impl_decl) {
                        const auto tps = fn->all_type_parameters();
                        if (tps.empty() || tps.size() != args.size()) return false;
                        for (std::size_t i = 0; i < tps.size(); ++i) {
                            const auto* bound = inst.binding.find(tps[i].name);
                            if (!bound || salus::detail::type_identity(*bound) != salus::detail::type_identity(args[i])) {
                                return false;
                            }
                        }
                        return true;
                    }
                    if (impl_decl->target_type_args.empty() || impl_decl->target_type_args.size() != args.size()) {
                        return false;
                    }
                    std::unordered_map<std::string, std::string> subst;
                    if (!inst.binding.parameter.empty()) {
                        subst.emplace(inst.binding.parameter,
                                      compact_type_spelling(salus::detail::type_spelling(inst.binding.argument)));
                    }
                    for (const auto& [k, v] : inst.binding.extra) {
                        subst.emplace(k, compact_type_spelling(salus::detail::type_spelling(v)));
                    }
                    for (std::size_t i = 0; i < args.size(); ++i) {
                        const std::string pat = compact_type_spelling(impl_decl->target_type_args[i].name);
                        if (const auto* bound = inst.binding.find(pat)) {
                            if (salus::detail::type_identity(*bound) != salus::detail::type_identity(args[i])) {
                                return false;
                            }
                            continue;
                        }
                        const std::string resolved_pat = compact_type_spelling(substitute_type_params(pat, subst));
                        const std::string arg_spell = compact_type_spelling(salus::detail::type_spelling(args[i]));
                        std::string arg_unqual = arg_spell;
                        if (args[i].structure && !args[i].structure->module.empty()) {
                            const std::string mod_prefix = args[i].structure->module + "::";
                            if (arg_unqual.starts_with(mod_prefix)) {
                                arg_unqual = arg_unqual.substr(mod_prefix.size());
                            }
                        }
                        if (resolved_pat != arg_spell && resolved_pat != arg_unqual) return false;
                    }
                    return true;
                };
                for (const auto& inst : analysis.method_instances) {
                    if (!inst || inst->origin != fn) continue;
                    const auto sit = analysis.signatures.find(&inst->body);
                    if (sit == analysis.signatures.end() || sit->second.params.empty()) {
                        if (failed_instance_matches_struct(*inst)) return false;
                        continue;
                    }
                    salus::detail::Type recv_t = sit->second.params.front();
                    recv_t.shared_structure = false;
                    recv_t.exclusive_structure = false;
                    if (salus::detail::type_identity(recv_t) != target_id) continue;
                    if (inst->failed) return false;
                    if (salus::detail::type_identity(sit->second.result) != target_id) return false;
                    if (phi_context && analysis.phi_impure_functions.contains(&inst->body)) return false;
                    return true;
                }
                const std::string concrete_target = compact_type_spelling(salus::detail::type_spelling(type));
                std::string unqual_target = concrete_target;
                if (!st->module.empty()) {
                    const std::string mod_prefix = st->module + "::";
                    if (unqual_target.starts_with(mod_prefix)) {
                        unqual_target = unqual_target.substr(mod_prefix.size());
                    }
                }
                if (!matches_generic_clone_return(*fn, impl_decl, concrete_target, unqual_target)) {
                    return false;
                }
                if (phi_context &&
                    (analysis.phi_impure_functions.contains(fn) || fn_has_obvious_phi_impurity(*fn, prog, &analysis))) {
                    return false;
                }
                return true;
            }
            const auto sit = analysis.signatures.find(fn);
            if (sit == analysis.signatures.end() || salus::detail::type_identity(sit->second.result) != target_id) {
                return false;
            }
            if (phi_context && analysis.phi_impure_functions.contains(fn)) {
                return false;
            }
            return true;
        };
        if (const auto mit = analysis.impl_methods.find(st); mit != analysis.impl_methods.end()) {
            if (std::ranges::any_of(mit->second, clone_candidate_eligible)) return true;
        }
        if (st->type_argument && st->decl) {
            for (const auto& [impl_st, methods] : analysis.impl_methods) {
                if (impl_st && impl_st->decl == st->decl &&
                    std::ranges::any_of(methods, clone_candidate_eligible)) {
                    return true;
                }
            }
        }
        if (st->decl) {
            const std::string target = st->decl->name + "::clone";
            for (const auto& fn : prog.functions) {
                if (fn.pos.file == st->decl->pos.file && fn.name == target && clone_candidate_eligible(&fn)) {
                    return true;
                }
            }
        }
    }
    return false;
}

template <class PushFn>
void emit_member_completions_for_type(const salus::detail::Type& type, const salus::Program& prog,
                                      const salus::detail::Analysis& analysis, const PushFn& push, int depth = 0) {
    if (depth > 2) return;
    using salus::detail::Kind;
    using salus::detail::StructInfo;
    if (type.kind == Kind::Struct && type.structure) {
        const StructInfo* st = type.structure;
        if (st->vector_element) {
            const std::string elem = salus::detail::type_spelling(*st->vector_element);
            push("len", 2, "fn len(&self) -> i32");
            push("is_empty", 2, "fn is_empty(&self) -> bool");
            push("push", 2, "fn push(&mut self, value: " + elem + ") -> void");
            push("pop", 2, "fn pop(&mut self) -> Option<" + elem + ">");
            push("clear", 2, "fn clear(&mut self) -> void");
            push("remove", 2, "fn remove(&mut self, index: i32) -> " + elem);
            push("swap_remove", 2, "fn swap_remove(&mut self, index: i32) -> " + elem);
            push("retain", 2, "fn retain(&mut self, predicate) -> void");
            push("map", 2, "fn map(self, f) -> Vec");
            push("filter", 2, "fn filter(self, predicate) -> Vec<" + elem + ">");
            push("fold", 2, "fn fold(self, init, f)");
            push("any", 2, "fn any(&self, predicate) -> bool");
            push("all", 2, "fn all(&self, predicate) -> bool");
            if (is_cloneable_completion_type(*st->vector_element, prog, analysis)) {
                push("clone", 2, "fn clone(&self) -> Vec<" + elem + ">");
            }
            return;
        }
        if (st->optional) {
            push("is_some", 2, "fn is_some(&self) -> bool");
            push("is_none", 2, "fn is_none(&self) -> bool");
            push("unwrap_or", 2, "fn unwrap_or(self, fallback)");
            push("map", 2, "fn map(self, f) -> Option");
            push("and_then", 2, "fn and_then(self, f) -> Option");
            if (!st->variants.empty() && !st->variants.front().fields.empty() &&
                is_cloneable_completion_type(st->variants.front().fields.front(), prog, analysis)) {
                push("clone", 2, "fn clone(&self) -> Option");
            }
            return;
        }
        if (st->result_kind != StructInfo::ResultKind::None) {
            push("is_ok", 2, "fn is_ok(&self) -> bool");
            push("is_err", 2, "fn is_err(&self) -> bool");
            push("unwrap_or", 2, "fn unwrap_or(self, fallback)");
            push("map", 2, "fn map(self, f) -> Result");
            push("map_or", 2, "fn map_or(self, fallback, f)");
            push("and_then", 2, "fn and_then(self, f) -> Result");
            push("map_err", 2, "fn map_err(self, f) -> Result");
            return;
        }
        if (st->arc) {
            push("clone", 2, "fn clone(&self) -> " + salus::detail::type_spelling(type));
            if (!st->fields.empty()) {
                emit_member_completions_for_type(st->fields[0], prog, analysis, push, depth + 1);
            }
            return;
        }
        if (st->sync_kind == StructInfo::SyncKind::Mutex) {
            push("lock", 2, "fn lock(&self) -> Result<MutexGuard, LockError>");
            push("try_lock", 2, "fn try_lock(&self) -> Result<MutexGuard, LockError>");
            push("is_poisoned", 2, "fn is_poisoned(&self) -> bool");
            push("clear_poison", 2, "fn clear_poison(&self) -> void");
            push("into_inner", 2, "fn into_inner(self) -> Result");
            return;
        }
        if (st->sync_kind == StructInfo::SyncKind::RwLock) {
            push("read", 2, "fn read(&self) -> Result<RwLockReadGuard, LockError>");
            push("try_read", 2, "fn try_read(&self) -> Result<RwLockReadGuard, LockError>");
            push("write", 2, "fn write(&self) -> Result<RwLockWriteGuard, LockError>");
            push("try_write", 2, "fn try_write(&self) -> Result<RwLockWriteGuard, LockError>");
            push("is_poisoned", 2, "fn is_poisoned(&self) -> bool");
            push("clear_poison", 2, "fn clear_poison(&self) -> void");
            push("into_inner", 2, "fn into_inner(self) -> Result");
            return;
        }
        if (st->sync_kind == StructInfo::SyncKind::MutexGuard ||
            st->sync_kind == StructInfo::SyncKind::RwLockWriteGuard) {
            push("get", 2, "fn get(&self)");
            push("set", 2, "fn set(&self, value) -> void");
            push("replace", 2, "fn replace(&self, value)");
            return;
        }
        if (st->sync_kind == StructInfo::SyncKind::RwLockReadGuard) {
            push("get", 2, "fn get(&self)");
            return;
        }
        if (st->decl && !st->decl->variants && !st->tuple && !st->bounded_range) {
            for (std::size_t fi = 0; fi < st->fields.size() && fi < st->decl->fields.size(); ++fi) {
                if (!st->module.empty() && !st->decl->fields[fi].exported) continue;
                push(st->decl->fields[fi].name, 5, salus::detail::type_spelling(st->fields[fi]));
            }
        }
        if (const auto mit = analysis.impl_methods.find(st); mit != analysis.impl_methods.end()) {
            for (const salus::Function* m : mit->second) {
                if (!m || !m->has_receiver()) continue;
                if (!st->module.empty() && m->pos.file != 0 && !m->exported &&
                    !analysis.concept_impl_methods.contains(m)) {
                    continue;
                }
                const auto sep = m->name.rfind("::");
                const std::string mname = (sep == std::string::npos) ? m->name : m->name.substr(sep + 2);
                push(mname, 2, format_fn_detail(*m, mname));
            }
        }
        if (st->decl) {
            const std::string prefix = st->decl->name + "::";
            for (const auto& fn : prog.functions) {
                if (!fn.name.starts_with(prefix) || !fn.has_receiver()) continue;
                if (!st->module.empty() && fn.pos.file != 0 && !fn.exported) continue;
                push(fn.name.substr(prefix.size()), 2, format_fn_detail(fn, fn.name.substr(prefix.size())));
            }
        }
        return;
    }
    switch (type.kind) {
    case Kind::Phi:
        if (!type.shared_structure) {
            push("reveal", 2, "fn reveal(self, reason: str)");
            push("map", 2, "fn map(self, f) -> Phi");
        }
        if (!type.element || is_cloneable_completion_type(*type.element, prog, analysis, true)) {
            push("clone", 2, "fn clone(&self) -> Self");
        }
        break;
    case Kind::PatientId:
        push("clone", 2, "fn clone(&self) -> PatientId");
        break;
    case Kind::Cell:
    case Kind::CellRef:
        push("get", 2, "fn get(&self)");
        push("set", 2, "fn set(&self, value) -> void");
        push("replace", 2, "fn replace(&self, value)");
        if (type.kind == Kind::Cell) push("into_inner", 2, "fn into_inner(self)");
        break;
    case Kind::Atomic:
        push("load", 2, "fn load(&self) -> i32");
        push("store", 2, "fn store(&self, value: i32) -> void");
        break;
    case Kind::Channel:
        push("send", 2, "async fn send(&self, value) -> bool");
        push("recv", 2, "async fn recv(&self) -> Option");
        break;
    case Kind::TaskScope:
        push("spawn", 2, "fn spawn(&self, future) -> void");
        push("spawn_parallel", 2, "fn spawn_parallel(&self, job: i32, priority?: task::Priority) -> void");
        push("join_next", 2, "async fn join_next(&self) -> i32");
        break;
    case Kind::Number:
    case Kind::Float32: {
        const std::string sp = salus::detail::type_spelling(type);
        push("min", 2, "fn min(self, other: " + sp + ") -> " + sp);
        push("max", 2, "fn max(self, other: " + sp + ") -> " + sp);
        push("is_nan", 2, "fn is_nan(self) -> bool");
        push("is_finite", 2, "fn is_finite(self) -> bool");
        break;
    }
    case Kind::Int32:
    case Kind::Int64:
        push("checked_convert", 2, "fn checked_convert(self) -> Option");
        push("round_convert", 2, "fn round_convert(self, mode: RoundingMode)");
        break;
    case Kind::Array:
        push("len", 2, "fn len(&self) -> i32");
        if (!type.element || !is_owned_completion_type(*type.element)) {
            push("clone", 2, "fn clone(&self) -> " + salus::detail::type_spelling(type));
        }
        break;
    case Kind::Slice:
        push("len", 2, "fn len(&self) -> i32");
        push("is_empty", 2, "fn is_empty(&self) -> bool");
        if (!type.element || !is_owned_completion_type(*type.element)) {
            push("get", 2, "fn get(&self, index: i32) -> Option");
            push("first", 2, "fn first(&self) -> Option");
            push("last", 2, "fn last(&self) -> Option");
        }
        break;
    case Kind::Point:
        push("distance", 2, "fn distance(self, other) -> f64[mm]");
        break;
    case Kind::Text:
        push("clone", 2, "fn clone(&self) -> String");
        break;
    default:
        break;
    }
}

inline bool is_copy_syntax_type(std::string_view raw, int depth = 0) {
    if (depth > 8) return false;
    const std::string_view s = trim_completion_view(raw);
    if (s.empty()) return false;
    if (s.starts_with("&mut ")) return false;
    if (s.starts_with('&') || s.starts_with("*const ") || s.starts_with("*mut ")) return true;
    if (s.starts_with('[') && s.ends_with(']') && s.size() >= 2) {
        const std::string_view inner = s.substr(1, s.size() - 2);
        const std::size_t semi = find_top_level_semicolon(inner);
        if (semi == std::string_view::npos) return false;
        return is_copy_syntax_type(inner.substr(0, semi), depth + 1);
    }
    if (s.starts_with('(') && s.ends_with(')') && s.size() >= 2) {
        return trim_completion_view(s.substr(1, s.size() - 2)).empty();
    }
    static constexpr std::string_view kCopyNames[] = {
        "i8",   "i16",        "i32",          "i64",           "u8",         "u16",       "u32",
        "u64",  "usize",      "f32",          "f64",           "bool",       "char",      "str",
        "void", "Duration",   "RoundingMode", "task::Priority","LoincCode",  "SnomedCode","AtomicI32",
    };
    for (const auto name : kCopyNames) {
        if (s == name) return true;
    }
    static constexpr std::string_view kCopyPrefixes[] = {
        "f64[", "f32[", "i32[", "i64[", "Code<", "Kcd<", "Point3<", "Affine<", "Range<",
    };
    for (const auto prefix : kCopyPrefixes) {
        if (s.starts_with(prefix)) return true;
    }
    return false;
}

inline bool is_cloneable_syntax_type(std::string_view raw, const salus::Program& prog, bool phi_context = false,
                                     int depth = 0) {
    if (depth > 8) return false;
    const std::string_view s = trim_completion_view(raw);
    if (s.empty()) return false;
    if (is_copy_syntax_type(s, depth)) return true;
    if (s == "PatientId" || s == "String" || (s.starts_with("Arc<") && s.ends_with('>'))) return true;
    if (s.starts_with("Phi<") && s.ends_with('>') && s.size() > 5) {
        return is_cloneable_syntax_type(s.substr(4, s.size() - 5), prog, true, depth + 1);
    }
    if (s.starts_with("Vec<") && s.ends_with('>') && s.size() > 5) {
        return is_cloneable_syntax_type(s.substr(4, s.size() - 5), prog, phi_context, depth + 1);
    }
    if (s.starts_with("Option<") && s.ends_with('>') && s.size() > 8) {
        return is_cloneable_syntax_type(s.substr(7, s.size() - 8), prog, phi_context, depth + 1);
    }
    if (s.ends_with('?') && s.size() > 1) {
        return is_cloneable_syntax_type(s.substr(0, s.size() - 1), prog, phi_context, depth + 1);
    }
    static constexpr std::string_view kNonCloneSyntaxPrefixes[] = {
        "[", "(", "Cell<", "Mutex<", "RwLock<", "Channel<", "Result<",
    };
    for (const auto prefix : kNonCloneSyntaxPrefixes) {
        if (s.starts_with(prefix)) return false;
    }
    const std::string full_target = compact_type_spelling(s);
    const std::size_t lt = s.find('<');
    const std::string_view base_name = trim_completion_view(lt == std::string_view::npos ? s : s.substr(0, lt));
    if (base_name.empty()) return false;
    const std::string direct_target = std::string(base_name) + "::clone";
    auto find_impl_decl = [&](const salus::Function& fn) -> const salus::ImplDecl* {
        for (const auto& impl_decl : prog.impls) {
            if (impl_decl.pos.file != fn.pos.file || impl_decl.target_type != base_name) continue;
            for (std::size_t i = 0; i < impl_decl.method_names.size() && i < impl_decl.method_positions.size(); ++i) {
                if (impl_decl.method_names[i] == "clone" && impl_decl.method_positions[i] == fn.pos) {
                    return &impl_decl;
                }
            }
        }
        return nullptr;
    };
    auto is_eligible_clone_fn = [&](const salus::Function& fn, const salus::ImplDecl* impl_decl) {
        if (!(fn.has_receiver() && fn.borrowed_receiver() && !fn.mutable_receiver() &&
              fn.params.size() == 1 && !fn.is_async)) {
            return false;
        }
        if (fn.type_parameter && !fn.uses_receiver_type_parameter) return false;
        if (fn.pos.file != 0 && !fn.exported && !impl_decl) return false;
        const std::string recv_spelling = compact_type_spelling(stripped_receiver_spelling(fn));
        if (!fn.type_parameter) {
            const std::string resolved_ret = compact_type_spelling(resolve_impl_result_spelling(fn, impl_decl));
            if (recv_spelling != full_target || resolved_ret != full_target) return false;
        } else {
            if (!matches_generic_clone_return(fn, impl_decl, full_target)) return false;
        }
        if (phi_context && fn_has_obvious_phi_impurity(fn, prog)) return false;
        return true;
    };
    for (const auto& fn : prog.functions) {
        const salus::ImplDecl* impl_decl = find_impl_decl(fn);
        const bool is_inherent_match = (fn.name == direct_target);
        if (!is_inherent_match && !impl_decl) continue;
        if (is_eligible_clone_fn(fn, impl_decl)) return true;
    }
    return false;
}

template <class PushFn>
void emit_completions_from_syntax_fallback(const std::string& text, std::string_view recv_text, int target_line,
                                           const PushFn& push) {
    try {
        std::vector<salus::Diagnostic> ignored;
        const salus::Program prog = salus::parse_for_check(text, ignored, 64);
        const salus::Function* enclosing = nullptr;
        for (const auto& fn : prog.functions) {
            if (fn.pos.file == 0 && fn.pos.line <= target_line) {
                if (!enclosing || fn.pos.line >= enclosing->pos.line) enclosing = &fn;
            }
        }
        std::string type_name;
        if (enclosing) {
            for (const auto& st : enclosing->body) {
                if (st.pos.line < target_line && st.name == recv_text && !st.annotation.name.empty()) {
                    type_name = st.annotation.name;
                }
            }
            if (type_name.empty()) {
                for (const auto& p : enclosing->params) {
                    if (p.name == recv_text) {
                        type_name = p.type.name;
                        break;
                    }
                }
            }
        }
        if (type_name.empty()) return;
        std::string_view base = type_name;
        const bool is_borrowed = base.starts_with('&');
        if (base.starts_with("&mut ")) base.remove_prefix(5);
        else if (base.starts_with('&')) base.remove_prefix(1);
        while (!base.empty() && base.front() == ' ') base.remove_prefix(1);

        if (base.starts_with("Vec<") || base == "Vec") {
            for (const char* m : {"len", "is_empty", "push", "pop", "clear", "remove", "retain",
                                  "map", "filter", "fold", "any", "all"}) {
                push(m, 2, "Vec method");
            }
            if (base == "Vec" || (base.ends_with('>') && base.size() > 5 &&
                                  is_cloneable_syntax_type(base.substr(4, base.size() - 5), prog, false))) {
                push("clone", 2, "Vec method");
            }
            return;
        }
        if (base.starts_with('[') && base.ends_with(']') && base.size() >= 2) {
            const std::string_view inner = base.substr(1, base.size() - 2);
            const std::size_t semi = find_top_level_semicolon(inner);
            if (semi == std::string_view::npos) {
                push("len", 2, "Slice method");
                push("is_empty", 2, "Slice method");
                if (is_copy_syntax_type(inner)) {
                    for (const char* m : {"get", "first", "last"}) {
                        push(m, 2, "Slice method");
                    }
                }
            } else {
                push("len", 2, "fn len(&self) -> i32");
                if (is_copy_syntax_type(inner.substr(0, semi))) {
                    push("clone", 2, "fn clone(&self) -> " + std::string(base));
                }
            }
            return;
        }
        if (base.starts_with("Option<") || base == "Option") {
            for (const char* m : {"is_some", "is_none", "unwrap_or", "map", "and_then"}) {
                push(m, 2, "Option method");
            }
            if (base == "Option" || (base.ends_with('>') && base.size() > 8 &&
                                     is_cloneable_syntax_type(base.substr(7, base.size() - 8), prog, false))) {
                push("clone", 2, "Option method");
            }
            return;
        }
        if (base.starts_with("Result<") || base == "Result") {
            for (const char* m : {"is_ok", "is_err", "unwrap_or", "map", "map_or", "and_then", "map_err"}) {
                push(m, 2, "Result method");
            }
            return;
        }
        if (base.starts_with("Phi<") || base == "Phi") {
            if (!is_borrowed) {
                push("reveal", 2, "fn reveal(self, reason: str)");
                push("map", 2, "fn map(self, f) -> Phi");
            }
            if (base == "Phi" || (base.ends_with('>') && base.size() > 5 &&
                                  is_cloneable_syntax_type(base.substr(4, base.size() - 5), prog, true))) {
                push("clone", 2, "fn clone(&self) -> Self");
            }
            return;
        }
        if (base == "PatientId") {
            push("clone", 2, "fn clone(&self) -> PatientId");
            return;
        }
        if (base.starts_with("Cell<") || base == "Cell") {
            push("get", 2, "fn get(&self)");
            push("set", 2, "fn set(&self, value) -> void");
            push("replace", 2, "fn replace(&self, value)");
            push("into_inner", 2, "fn into_inner(self)");
            return;
        }
        if (base.starts_with("Mutex<") || base == "Mutex") {
            push("lock", 2, "fn lock(&self) -> Result<MutexGuard, LockError>");
            push("try_lock", 2, "fn try_lock(&self) -> Result<MutexGuard, LockError>");
            push("is_poisoned", 2, "fn is_poisoned(&self) -> bool");
            push("clear_poison", 2, "fn clear_poison(&self) -> void");
            push("into_inner", 2, "fn into_inner(self) -> Result");
            return;
        }
        if (base.starts_with("RwLock<") || base == "RwLock") {
            push("read", 2, "fn read(&self) -> Result<RwLockReadGuard, LockError>");
            push("try_read", 2, "fn try_read(&self) -> Result<RwLockReadGuard, LockError>");
            push("write", 2, "fn write(&self) -> Result<RwLockWriteGuard, LockError>");
            push("try_write", 2, "fn try_write(&self) -> Result<RwLockWriteGuard, LockError>");
            push("is_poisoned", 2, "fn is_poisoned(&self) -> bool");
            push("clear_poison", 2, "fn clear_poison(&self) -> void");
            push("into_inner", 2, "fn into_inner(self) -> Result");
            return;
        }
        if (base == "AtomicI32") {
            push("load", 2, "fn load(&self) -> i32");
            push("store", 2, "fn store(&self, value: i32) -> void");
            return;
        }
        if (base.starts_with("Channel<")) {
            push("send", 2, "async fn send(&self, value) -> bool");
            push("recv", 2, "async fn recv(&self) -> Option");
            return;
        }
        const auto gen_pos = base.find('<');
        const std::string struct_name(gen_pos == std::string_view::npos ? base : base.substr(0, gen_pos));
        for (const auto& st : prog.structures) {
            if (st.name == struct_name && !st.variants) {
                for (const auto& field : st.fields) push(field.name, 5, field.type.name);
            }
        }
        const std::string prefix = struct_name + "::";
        for (const auto& fn : prog.functions) {
            if (fn.name.starts_with(prefix) && fn.has_receiver()) {
                push(fn.name.substr(prefix.size()), 2, format_fn_detail(fn, fn.name.substr(prefix.size())));
            }
        }
    } catch (...) {
    }
}

struct TraceAttrStringCtx {
    std::string prefix;
    std::size_t value_start_byte = 0;
};

std::optional<TraceAttrStringCtx> trace_attr_string_at(const std::string& line, std::size_t col) {
    bool in_str = false;
    std::size_t quote_col = 0;
    for (std::size_t i = 0; i < col && i < line.size(); ++i) {
        if (line[i] == '"' && (i == 0 || line[i - 1] != '\\')) {
            if (!in_str) {
                in_str = true;
                quote_col = i;
            } else {
                in_str = false;
            }
        }
    }
    if (!in_str) return std::nullopt;
    const auto attr_start = line.rfind("#[", quote_col);
    if (attr_start == std::string::npos) return std::nullopt;
    const auto close_br = line.find(']', attr_start + 2);
    if (close_br != std::string::npos && close_br < quote_col) return std::nullopt;
    std::size_t name_start = attr_start + 2;
    while (name_start < quote_col && (line[name_start] == ' ' || line[name_start] == '\t')) ++name_start;
    std::size_t name_end = name_start;
    while (name_end < quote_col && is_ident_char(line[name_end])) ++name_end;
    const std::string_view attr_name = std::string_view(line).substr(name_start, name_end - name_start);
    if (attr_name != "req" && attr_name != "risk_control" && attr_name != "verifies") return std::nullopt;
    const auto open_p = line.find('(', name_end);
    if (open_p == std::string::npos || open_p >= quote_col) return std::nullopt;
    if (attr_name == "risk_control") {
        // Complete the primary RC ID, not secondary key=value string arguments such as hazard = "...".
        const std::string_view args_slice = std::string_view(line).substr(open_p + 1, quote_col - (open_p + 1));
        if (args_slice.find('=') != std::string_view::npos) return std::nullopt;
    }
    return TraceAttrStringCtx{line.substr(quote_col + 1, col - (quote_col + 1)), quote_col + 1};
}

std::string make_range_json(int line, int start_col, int end_col);
std::map<std::string, std::string> collect_workspace_files(
    const std::optional<std::filesystem::path>& workspace_root,
    const std::unordered_map<std::string, LspSession::CachedDoc>& docs,
    const std::string* pinned_uri = nullptr);

std::vector<std::string> collect_trace_ids(LspSession& session, const std::string& uri) {
    std::vector<std::string> ids;
    std::set<std::string> seen;
    auto push_id = [&](const std::string& id) {
        if (id.empty() || seen.count(id)) return;
        const bool ok = std::isalnum(static_cast<unsigned char>(id.front())) &&
                        std::all_of(id.begin(), id.end(), [](char c) {
                            const auto u = static_cast<unsigned char>(c);
                            return std::isalnum(u) || c == '_' || c == '-' || c == '.';
                        });
        if (ok) {
            seen.insert(id);
            ids.push_back(id);
        }
    };
    if (const auto p = uri_to_path(uri)) {
        if (const auto proj = resolve_project_for(session, *p); proj && proj->requirements_path) {
            if (const auto req_text = salus::cli::read_file(proj->requirements_path->string())) {
                std::istringstream in(*req_text);
                std::string raw_line;
                while (std::getline(in, raw_line)) {
                    std::size_t i = 0;
                    while (i < raw_line.size() && (raw_line[i] == ' ' || raw_line[i] == '\t' || raw_line[i] == '-' ||
                                                   raw_line[i] == '|')) {
                        ++i;
                    }
                    if (i >= raw_line.size() || raw_line[i] == '#') continue;
                    std::size_t j = i;
                    while (j < raw_line.size()) {
                        const auto u = static_cast<unsigned char>(raw_line[j]);
                        if (std::isalnum(u) || raw_line[j] == '_' || raw_line[j] == '-' || raw_line[j] == '.') ++j;
                        else break;
                    }
                    if (j > i) push_id(raw_line.substr(i, j - i));
                }
            }
        }
    }
    const auto ws_root = workspace_scan_root(session, uri);
    for (const auto& [f_uri, f_text] : collect_workspace_files(ws_root, session.docs)) {
        (void)f_uri;
        std::size_t pos = 0;
        while ((pos = f_text.find("#[", pos)) != std::string::npos) {
            const std::size_t end_b = f_text.find(']', pos + 2);
            if (end_b == std::string::npos) break;
            const std::string_view attr = std::string_view(f_text).substr(pos + 2, end_b - (pos + 2));
            if (attr.find("req") != std::string_view::npos ||
                attr.find("risk_control") != std::string_view::npos) {
                const auto q1 = attr.find('"');
                if (q1 != std::string_view::npos) {
                    const auto q2 = attr.find('"', q1 + 1);
                    if (q2 != std::string_view::npos) push_id(std::string(attr.substr(q1 + 1, q2 - (q1 + 1))));
                }
            }
            pos = end_b + 1;
        }
    }
    return ids;
}

std::string build_completions(LspSession& session, const std::string& uri, const std::string& text,
                              std::int64_t line_idx, std::int64_t ch_idx) {
    const std::string line = line_at(text, line_idx);
    const std::size_t col =
        ch_idx < 0 ? 0 : std::min<std::size_t>(utf16_to_utf8_byte(line, ch_idx), line.size());

    if (const auto attr_ctx = trace_attr_string_at(line, col)) {
        const int start_u16 = utf8_byte_to_utf16(line, attr_ctx->value_start_byte);
        const int end_u16 = static_cast<int>(ch_idx < start_u16 ? start_u16 : ch_idx);
        const std::string range_json = make_range_json(static_cast<int>(line_idx), start_u16, end_u16);
        std::vector<std::string> attr_items;
        for (const auto& id : collect_trace_ids(session, uri)) {
            if (!starts_with_icase(id, attr_ctx->prefix)) continue;
            attr_items.push_back("{\"label\":" + salus::editor::json_quoted(id) +
                                 ",\"kind\":12,\"detail\":\"Requirement / Risk Control ID\",\"textEdit\":{\"range\":" +
                                 range_json + ",\"newText\":" + salus::editor::json_quoted(id) + "}}");
        }
        std::string out = "[";
        for (std::size_t i = 0; i < attr_items.size(); ++i) {
            if (i) out.push_back(',');
            out += attr_items[i];
        }
        out.push_back(']');
        return out;
    }

    std::size_t word_start = col;
    while (word_start > 0 && is_ident_or_utf8(line[word_start - 1])) --word_start;
    std::size_t word_end = col;
    while (word_end < line.size() && is_ident_or_utf8(line[word_end])) ++word_end;
    const std::string prefix = line.substr(word_start, col - word_start);

    std::vector<std::string> items;
    std::set<std::string> seen;
    auto push = [&](const std::string& label, int kind, const std::string& detail = {}) {
        if (!starts_with_icase(label, prefix)) return;
        if (!seen.insert(label).second) return;
        items.push_back(make_completion_item(label, kind, detail));
    };

    const auto root = module_root_for(session, uri, session.workspace_root);
    const std::string before = line.substr(0, word_start);
    const auto trimmed_first = line.find_first_not_of(" \t");
    const bool is_import_line = trimmed_first != std::string::npos &&
                                std::string_view(line).substr(trimmed_first).starts_with("import");

    // Case 1: `import salus.<prefix>`
    if (is_import_line && before.ends_with("salus.")) {
        for (const auto& m : salus::modules::list_stdlib_modules(root ? root : session.workspace_root)) {
            push(m, 9, "salus." + m);
        }
    } else if (word_start >= 2 && line[word_start - 1] == ':' && line[word_start - 2] == ':') {
        // Case 2: `<qualifier>::<prefix>`
        std::size_t qend = word_start - 2;
        std::size_t qstart = qend;
        while (qstart > 0 && is_ident_or_utf8(line[qstart - 1])) --qstart;
        std::size_t full_qstart = qstart;
        while (full_qstart >= 2 && line[full_qstart - 1] == ':' && line[full_qstart - 2] == ':') {
            const std::size_t seg_end = full_qstart - 2;
            std::size_t seg_start = seg_end;
            while (seg_start > 0 && is_ident_or_utf8(line[seg_start - 1])) --seg_start;
            if (seg_start == seg_end) break;
            full_qstart = seg_start;
        }
        const std::string qualifier = line.substr(qstart, qend - qstart);
        const std::string full_qualifier = line.substr(full_qstart, qend - full_qstart);
        bool resolved_module_alias = false;
        if (!qualifier.empty() && full_qualifier == qualifier) {
            const auto aliases = parse_import_aliases(session, uri, text);
            if (const auto ait = aliases.find(qualifier); ait != aliases.end()) {
                if (const auto mod = resolve_imported_module(session, ait->second, root); mod && mod->program) {
                    resolved_module_alias = true;
                    for (const auto& fn : mod->program->functions) {
                        if (!fn.exported || fn.name.find("::") != std::string::npos) continue;
                        push(fn.name, 3, format_fn_detail(fn));
                    }
                    for (const auto& st : mod->program->structures) {
                        if (!st.exported) continue;
                        push(st.name, st.variants ? 13 : 22, (st.variants ? "enum " : "struct ") + st.name);
                    }
                    for (const auto& c : mod->program->constants) {
                        if (!c.exported) continue;
                        push(c.name, 21, "const " + c.name + ": " + c.type.name);
                    }
                }
            }
        }
        if (!resolved_module_alias && !qualifier.empty()) {
            if (full_qualifier == "task::Priority") {
                push("Low", 20, "task::Priority::Low");
                push("Normal", 20, "task::Priority::Normal");
                push("High", 20, "task::Priority::High");
            } else if (full_qualifier == qualifier) {
                // Check local/cached enum variants.
                const auto doc_it = session.docs.find(uri);
                const salus::Program* prog_ptr = nullptr;
                std::optional<salus::Program> recovered_prog;
                std::shared_ptr<const salus::Program> parsed_local = get_parsed_program(session, uri, text);
                if (parsed_local) {
                    prog_ptr = parsed_local.get();
                } else {
                    try {
                        std::vector<salus::Diagnostic> ignored;
                        recovered_prog.emplace(salus::parse_for_check(text, ignored, 64));
                        prog_ptr = &*recovered_prog;
                    } catch (...) {
                        if (doc_it != session.docs.end() && doc_it->second.last_good_program) {
                            prog_ptr = &*doc_it->second.last_good_program;
                        }
                    }
                }
                if (prog_ptr) {
                    for (const auto& st : prog_ptr->structures) {
                        if (st.variants && st.name == qualifier) {
                            for (const auto& var : *st.variants) {
                                push(var.name.name, 20, st.name + "::" + var.name.name);
                            }
                        }
                    }
                }

                // Builtin compiler namespaces matching engine_checker_calls.cpp.
                if (qualifier == "io") {
                push("println", 3, "fn println(v) -> void");
                push("eprintln", 3, "fn eprintln(v) -> void");
                push("read_line", 3, "fn read_line() -> String");
            } else if (qualifier == "time") {
                push("now", 3, "fn now() -> i32");
                push("sleep_until", 3, "async fn sleep_until(ms: i32) -> void");
                push("now_unix_ms", 3, "fn now_unix_ms() -> i64");
                push("monotonic_ms", 3, "fn monotonic_ms() -> i64");
            } else if (qualifier == "log") {
                push("info", 3, "fn info(msg: str) -> void");
            } else if (qualifier == "trace") {
                push("audit", 3, "fn audit(msg: str) -> void");
            } else if (qualifier == "dev") {
                push("breakpoint_if", 3, "fn breakpoint_if(cond: bool, msg: str) -> void");
                push("trace", 3, "fn trace(tag: str, val) -> void");
            } else if (qualifier == "env") {
                push("arg_count", 3, "fn arg_count() -> i32");
                push("arg", 3, "fn arg(idx: i32) -> str");
                push("has", 3, "fn has(name: str) -> i32");
                push("get", 3, "fn get(name: str) -> str");
            } else if (qualifier == "fs") {
                push("mkdir_all", 3, "fn mkdir_all(path: str) -> i32");
                push("list_dir", 3, "fn list_dir(path: str) -> str");
            } else if (qualifier == "file") {
                push("read", 3, "fn read(path: str, buf: &mut Bytes) -> i32");
                push("publish_new", 3, "fn publish_new(path: str, buf: &mut Bytes) -> i32");
                push("write", 3, "fn write(path: str, buf: &mut Bytes) -> i32");
                push("append", 3, "fn append(path: str, buf: &mut Bytes) -> i32");
                push("exists", 3, "fn exists(path: str) -> i32");
                push("size", 3, "fn size(path: str) -> i64");
                push("remove", 3, "fn remove(path: str) -> i32");
            } else if (qualifier == "text") {
                push("field", 3, "fn field(line: str, sep: str, idx: i32) -> str");
                push("field_count", 3, "fn field_count(line: str, sep: str) -> i32");
                push("byte_len", 3, "fn byte_len(s: str) -> i32");
                push("contains_only", 3, "fn contains_only(s: str, chars: str) -> bool");
                push("trim", 3, "fn trim(s: str) -> str");
                push("contains", 3, "fn contains(s: str, pat: str) -> bool");
                push("starts_with", 3, "fn starts_with(s: str, prefix: str) -> bool");
                push("ends_with", 3, "fn ends_with(s: str, suffix: str) -> bool");
                push("replace", 3, "fn replace(s: str, from: str, to: str) -> String");
                push("byte_at", 3, "fn byte_at(s: str, idx: i32) -> Result<u8, i32>");
                push("slice", 3, "fn slice(s: str, start: i32, end: i32) -> str");
                push("index_of", 3, "fn index_of(s: str, pat: str) -> i32");
                push("parse_i32_ok", 3, "fn parse_i32_ok(s: str) -> bool");
                push("parse_i32", 3, "fn parse_i32(s: str) -> i32");
                push("parse_i64_ok", 3, "fn parse_i64_ok(s: str) -> bool");
                push("parse_i64", 3, "fn parse_i64(s: str) -> i64");
            } else if (qualifier == "bytes") {
                push("new", 3, "fn new(cap: i32) -> Bytes");
                push("from_text", 3, "fn from_text(s: str, cap: i32) -> Bytes");
                push("to_text", 3, "fn to_text(b: &mut Bytes) -> str");
                push("is_valid_utf8", 3, "fn is_valid_utf8(b: &mut Bytes) -> i32");
                push("len", 3, "fn len(b: &mut Bytes) -> i32");
                push("get", 3, "fn get(b: &mut Bytes, idx: i32) -> i32");
                push("push", 3, "fn push(b: &mut Bytes, v: i32) -> void");
                push("clear", 3, "fn clear(b: &mut Bytes) -> void");
                push("drop", 3, "fn drop(b: Bytes) -> void");
            } else if (qualifier == "map") {
                push("new", 3, "fn new() -> StrMap");
                push("set", 3, "fn set(m: &mut StrMap, k: str, v: str) -> void");
                push("get", 3, "fn get(m: &mut StrMap, k: str) -> str");
                push("has", 3, "fn has(m: &mut StrMap, k: str) -> i32");
                push("remove", 3, "fn remove(m: &mut StrMap, k: str) -> i32");
                push("len", 3, "fn len(m: &mut StrMap) -> i32");
                push("keys", 3, "fn keys(m: &mut StrMap) -> str");
                push("drop", 3, "fn drop(m: StrMap) -> void");
            } else if (qualifier == "json") {
                push("valid", 3, "fn valid(s: str) -> i32");
                push("has", 3, "fn has(s: str, ptr: str) -> i32");
                push("get_str", 3, "fn get_str(s: str, ptr: str) -> str");
                push("get_i64", 3, "fn get_i64(s: str, ptr: str) -> i64");
                push("get_num_str", 3, "fn get_num_str(s: str, ptr: str) -> str");
                push("is_str", 3, "fn is_str(s: str, ptr: str) -> i32");
                push("is_i64", 3, "fn is_i64(s: str, ptr: str) -> i32");
                push("escape", 3, "fn escape(s: str) -> str");
                push("array_len", 3, "fn array_len(s: str, ptr: str) -> i32");
            } else if (qualifier == "tcp") {
                push("listen_loopback_plaintext", 3, "fn listen_loopback_plaintext(port: i32) -> TcpListener");
                push("listen_addr", 3, "fn listen_addr(host: str, port: i32) -> TcpListener");
                push("port", 3, "fn port(l: &mut TcpListener) -> i32");
                push("accept", 3, "fn accept(l: &mut TcpListener, timeout_ms: i32) -> TcpStream");
                push("connect_loopback_plaintext", 3, "fn connect_loopback_plaintext(port: i32, timeout_ms: i32) -> TcpStream");
                push("try_connect_loopback_plaintext", 3, "fn try_connect_loopback_plaintext(port: i32, timeout_ms: i32) -> TcpStream");
                push("connect_addr", 3, "fn connect_addr(host: str, port: i32, timeout_ms: i32) -> TcpStream");
                push("try_connect_addr", 3, "fn try_connect_addr(host: str, port: i32, timeout_ms: i32) -> TcpStream");
                push("connect_status", 3, "fn connect_status(s: &mut TcpStream) -> i32");
                push("read", 3, "fn read(s: &mut TcpStream, b: &mut Bytes, max: i32, timeout_ms: i32) -> i32");
                push("write", 3, "fn write(s: &mut TcpStream, b: &mut Bytes, timeout_ms: i32) -> i32");
                push("close_stream", 3, "fn close_stream(s: TcpStream) -> void");
                push("close_listener", 3, "fn close_listener(l: TcpListener) -> void");
            } else if (qualifier == "term") {
                push("is_tty", 3, "fn is_tty() -> i32");
                push("open", 3, "fn open() -> Terminal");
                push("cols", 3, "fn cols(t: &mut Terminal) -> i32");
                push("rows", 3, "fn rows(t: &mut Terminal) -> i32");
                push("write", 3, "fn write(t: &mut Terminal, b: &mut Bytes) -> i32");
                push("read_event", 3, "fn read_event(t: &mut Terminal, timeout_ms: i32) -> i32");
                push("close", 3, "fn close(t: Terminal) -> void");
            } else if (qualifier == "task") {
                push("scope", 3, "fn scope(body)");
                push("timeout_at", 3, "fn timeout_at(deadline: i32, body)");
                push("supervise", 3, "async fn supervise(max_restarts: i32, window: i32, child, on_fail: fn(i32)) -> bool");
                push("Priority", 13, "enum Priority { Low, Normal, High }");
            } else if (qualifier == "channel") {
                push("bounded", 3, "fn bounded(cap: i32) -> Channel<i32>");
            } else if (qualifier == "Phi" || qualifier == "Vec" || qualifier == "Arc" ||
                       qualifier == "Cell" || qualifier == "Mutex" || qualifier == "RwLock" ||
                       qualifier == "AtomicI32" || qualifier == "Point3") {
                push("new", 3, "fn new(...)");
            } else if (qualifier == "LockError") {
                push("Poisoned", 20, "LockError::Poisoned");
                push("WouldBlock", 20, "LockError::WouldBlock");
            } else if (qualifier == "Duration") {
                push("from_secs_f64", 3, "fn from_secs_f64(secs: f64) -> Duration");
            } else if (qualifier == "String") {
                push("from", 3, "fn from(s: str) -> String");
            } else if (qualifier == "Affine") {
                push("flip_xy", 3, "fn flip_xy() -> Affine");
            } else if (qualifier == "u8") {
                push("try_from", 3, "fn try_from(v: i32) -> Option<u8>");
            } else if (qualifier == "Cel" || qualifier == "DegF") {
                push("from_absolute", 3, "fn from_absolute(v)");
            } else if (qualifier == "loinc" || qualifier == "snomed" || qualifier == "kcd8" || qualifier == "kcd9") {
                push("parse", 3, "fn parse(code: str) -> Result");
            } else if (qualifier == "RoundingMode") {
                push("Trunc", 20, "RoundingMode::Trunc");
                push("Floor", 20, "RoundingMode::Floor");
                push("Ceil", 20, "RoundingMode::Ceil");
                push("HalfUp", 20, "RoundingMode::HalfUp");
                push("HalfEven", 20, "RoundingMode::HalfEven");
            }
            }
        }
    } else if (!is_import_line && word_start >= 1 && line[word_start - 1] == '.' &&
               !(word_start >= 2 && line[word_start - 2] == '.')) {
        // Case 3: Dot completion `<receiver>.<prefix>` via live checker types.
        const std::size_t dot_col = word_start - 1;
        std::size_t r = dot_col;
        while (r > 0 && (line[r - 1] == ' ' || line[r - 1] == '\t')) --r;
        const std::size_t recv_end = r;
        while (r > 0) {
            const char c = line[r - 1];
            if (c == ')' || c == ']') {
                const char open = (c == ')') ? '(' : '[';
                const char close = c;
                int depth = 1;
                --r;
                bool in_str = false;
                while (r > 0 && depth > 0) {
                    --r;
                    if (line[r] == '"' && (r == 0 || line[r - 1] != '\\')) in_str = !in_str;
                    if (!in_str) {
                        if (line[r] == close) ++depth;
                        else if (line[r] == open) --depth;
                    }
                }
                continue;
            }
            if (is_ident_or_utf8(c) || c == '.') {
                --r;
                continue;
            }
            if (c == ':' && r >= 2 && line[r - 2] == ':') {
                r -= 2;
                continue;
            }
            break;
        }
        while (r < recv_end && line[r] == '.') ++r;
        const std::string recv_text = line.substr(r, recv_end - r);

        if (!recv_text.empty()) {
            const int target_line = static_cast<int>(line_idx) + 1;
            const bool has_bom = (line_idx == 0) && text.starts_with("\xEF\xBB\xBF");
            const int col_start = utf8_byte_to_codepoint_col(line, r, has_bom);
            const int col_end = utf8_byte_to_codepoint_col(line, recv_end, has_bom);
            const auto reader = make_doc_reader(session);
            const std::string label = uri_to_path(uri) ? uri_to_path(uri)->string() : uri;

            std::optional<salus::Program> solved_prog;
            std::optional<salus::detail::Analysis> solved_analysis;
            std::optional<salus::detail::Type> solved_type;
            std::optional<salus::Program> parsed_cand_prog;
            std::string parsed_cand_src;

            const auto variants = build_dot_shadow_variants(text, line_idx, dot_col, word_end);
            for (const std::string& candidate : variants) {
                try {
                    salus::Program cand_prog = salus::parse(candidate);
                    try {
                        std::vector<salus::modules::File> files{{label, candidate, {}}};
                        if (root && salus::modules::first_local_import(cand_prog)) {
                            try {
                                salus::modules::link(cand_prog, root, files, reader);
                            } catch (const salus::Diagnostic&) {
                                try {
                                    salus::modules::link_standard(cand_prog);
                                } catch (...) {
                                }
                            }
                        } else {
                            try {
                                salus::modules::link_standard(cand_prog);
                            } catch (...) {
                            }
                        }
                        salus::detail::Analysis cand_analysis;
                        salus::detail::analyze_document(cand_prog, cand_analysis);
                        if (const salus::Expr* expr = find_expr_in_program(cand_prog, target_line, col_start, col_end)) {
                            if (const auto eit = cand_analysis.exprs.find(expr); eit != cand_analysis.exprs.end()) {
                                solved_type = eit->second.type;
                                solved_prog = std::move(cand_prog);
                                solved_analysis = std::move(cand_analysis);
                                break;
                            }
                        }
                    } catch (...) {
                    }
                    if (!parsed_cand_prog) {
                        parsed_cand_prog = std::move(cand_prog);
                        parsed_cand_src = candidate;
                    }
                } catch (...) {
                }
            }

            if (solved_type && solved_prog && solved_analysis) {
                emit_member_completions_for_type(*solved_type, *solved_prog, *solved_analysis, push);
            } else {
                const std::size_t recv_offset = utf16_pos_to_offset(text, line_idx, 0) + r;
                std::optional<salus::Program> recovered_prog;
                std::string recovered_src;
                const salus::Program* check_prog = nullptr;
                const std::string* check_src = nullptr;
                bool check_parse_clean = false;
                if (parsed_cand_prog) {
                    check_prog = &*parsed_cand_prog;
                    check_src = &parsed_cand_src;
                    check_parse_clean = true;
                } else {
                    const std::string& seed = variants.empty() ? text : variants.front();
                    try {
                        std::vector<salus::Diagnostic> ignored;
                        recovered_prog.emplace(salus::parse_for_check(seed, ignored, 64));
                        check_prog = &*recovered_prog;
                        check_src = &seed;
                        check_parse_clean = ignored.empty();
                    } catch (...) {
                    }
                }
                const TaskScopeBinderState cur_scope_state = (check_prog && check_src)
                    ? classify_enclosing_task_scope_binder(
                          *check_prog, *check_src, recv_offset, target_line, recv_text, check_parse_clean)
                    : TaskScopeBinderState::Unparsed;
                if (cur_scope_state == TaskScopeBinderState::Active) {
                    salus::detail::Type ts;
                    ts.kind = salus::detail::Kind::TaskScope;
                    salus::detail::Analysis empty_analysis;
                    emit_member_completions_for_type(ts, *check_prog, empty_analysis, push);
                } else if (cur_scope_state == TaskScopeBinderState::Shadowed) {
                    emit_completions_from_syntax_fallback(text, recv_text, target_line, push);
                } else {
                    const auto doc_it = session.docs.find(uri);
                    const LspSession::CachedDoc* cdoc = doc_it != session.docs.end() ? &doc_it->second : nullptr;
                    auto fallback_ty = infer_type_from_last_good(cdoc, recv_text, target_line);
                    if (fallback_ty && fallback_ty->kind == salus::detail::Kind::TaskScope &&
                        cur_scope_state == TaskScopeBinderState::ConfirmedAbsent) {
                        fallback_ty.reset();
                    }
                    if (fallback_ty && cdoc && cdoc->last_good_program && cdoc->last_good_analysis) {
                        emit_member_completions_for_type(*fallback_ty, *cdoc->last_good_program,
                                                         *cdoc->last_good_analysis, push);
                    } else if (cur_scope_state == TaskScopeBinderState::Unparsed &&
                               cdoc && cdoc->last_good_program &&
                               classify_enclosing_task_scope_binder(
                                   *cdoc->last_good_program, text, recv_offset, target_line, recv_text, true) ==
                                   TaskScopeBinderState::Active) {
                        salus::detail::Type ts;
                        ts.kind = salus::detail::Kind::TaskScope;
                        emit_member_completions_for_type(ts, *cdoc->last_good_program,
                                                         *cdoc->last_good_analysis, push);
                    } else {
                        emit_completions_from_syntax_fallback(text, recv_text, target_line, push);
                    }
                }
            }
        }
    } else {
        // Case 4: Document symbols + keywords + real built-in types
        const auto inspected = JsonParser(inspect_document_json(session, uri, text)).parse();
        if (inspected && inspected->get("symbols")) {
            for (const auto& sym : inspected->get("symbols")->as_array()) {
                const std::string name = sym.get("name") ? sym.get("name")->as_string() : "";
                if (name.empty()) continue;
                const int kind = sym.get("kind") ? static_cast<int>(sym.get("kind")->as_int(6)) : 6;
                const std::string detail = sym.get("detail") ? sym.get("detail")->as_string() : "";
                push(name, kind == 12 ? 3 : kind == 23 ? 22 : kind == 10 ? 13 : kind == 8 ? 5 : 6, detail);
            }
        }
        static const char* kKeywords[] = {
            "fn", "let", "var", "const", "struct", "enum", "export", "import", "module",
            "return", "if", "else", "while", "for", "in", "match", "async", "await",
            "pre", "post", "assert", "true", "false", "Some", "None", "Ok", "Err",
            "concept", "impl",
        };
        for (const char* kw : kKeywords) push(kw, 14, "keyword");
        static const char* kTypes[] = {
            "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "usize", "f32", "f64", "bool", "char", "str", "String",
            "void", "Vec", "Option", "Result", "Phi", "Arc", "Cell", "Mutex", "RwLock", "MutexGuard",
            "RwLockReadGuard", "RwLockWriteGuard", "LockError", "AtomicI32", "Bytes",
            "TcpListener", "TcpStream", "Terminal", "StrMap", "Duration",
        };
        for (const char* ty : kTypes) push(ty, 25, "type");
    }

    std::string out = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) out.push_back(',');
        out += items[i];
    }
    out.push_back(']');
    return out;
}

std::optional<std::string> resolve_cross_file_definition(LspSession& session, const std::string& uri,
                                                         const std::string& text, std::int64_t line_idx,
                                                         std::int64_t ch_idx) {
    const auto qual = qualified_ident_at(text, line_idx, ch_idx);
    if (!qual) return std::nullopt;
    const auto aliases = parse_import_aliases(session, uri, text);
    const auto it = aliases.find(qual->first);
    if (it != aliases.end()) {
        const auto mod =
            resolve_imported_module(session, it->second, module_root_for(session, uri, session.workspace_root));
        if (mod && mod->program && !mod->uri.empty()) {
            std::optional<salus::Position> found;
            for (const auto& fn : mod->program->functions) {
                if (fn.name == qual->second) { found = fn.pos; break; }
            }
            if (!found) {
                for (const auto& st : mod->program->structures) {
                    if (st.name == qual->second) { found = st.pos; break; }
                }
            }
            if (!found) {
                for (const auto& c : mod->program->constants) {
                    if (c.name == qual->second) { found = c.pos; break; }
                }
            }
            if (found) {
                const int ln = std::max(0, found->line - 1);
                const auto [col, end_col] = token_span_utf16(mod->text, found->line, found->column);
                return "{\"uri\":" + salus::editor::json_quoted(mod->uri) +
                       ",\"range\":{\"start\":{\"line\":" + std::to_string(ln) + ",\"character\":" +
                       std::to_string(col) + "},\"end\":{\"line\":" + std::to_string(ln) + ",\"character\":" +
                       std::to_string(std::max(end_col, col + static_cast<int>(qual->second.size()))) + "}}}";
            }
        }
    }
    return std::nullopt;
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

std::string make_range_json(int start_line, int start_col, int end_line, int end_col) {
    return "{\"start\":{\"line\":" + std::to_string(start_line) + ",\"character\":" + std::to_string(start_col) +
           "},\"end\":{\"line\":" + std::to_string(end_line) + ",\"character\":" + std::to_string(end_col) + "}}";
}

std::string make_range_json(int line, int start_col, int end_col) {
    return make_range_json(line, start_col, line, end_col);
}

std::map<std::string, std::string> collect_workspace_files(
    const std::optional<std::filesystem::path>& workspace_root,
    const std::unordered_map<std::string, LspSession::CachedDoc>& docs,
    const std::string* pinned_uri) {
    std::map<std::string, std::string> files;
    std::unordered_map<std::string, std::string> canon_to_uri;
    if (workspace_root && std::filesystem::is_directory(*workspace_root)) {
        std::error_code ec;
        for (auto it = std::filesystem::recursive_directory_iterator(*workspace_root, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
            const auto& p = it->path();
            const std::string fname = p.filename().string();
            if (it->is_directory(ec)) {
                if (fname == ".git" || fname == ".salus-build" || fname == "build" || fname == "node_modules") {
                    it.disable_recursion_pending();
                }
                continue;
            }
            if (p.extension() != ".sal") continue;
            if (const auto text = salus::cli::read_file(p.string())) {
                const std::string fu = path_to_uri(p);
                const std::string ckey = canonical_uri_key(fu);
                if (const auto prev = canon_to_uri.find(ckey); prev != canon_to_uri.end() && prev->second != fu) {
                    files.erase(prev->second);
                }
                canon_to_uri[ckey] = fu;
                files[fu] = *text;
            }
        }
    }
    const std::optional<std::string> pinned_key =
        (pinned_uri && docs.contains(*pinned_uri))
            ? std::optional<std::string>(canonical_uri_key(*pinned_uri))
            : std::nullopt;
    std::vector<std::pair<std::string, const LspSession::CachedDoc*>> sorted_docs;
    sorted_docs.reserve(docs.size());
    for (const auto& [u, doc] : docs) sorted_docs.emplace_back(u, &doc);
    std::sort(sorted_docs.begin(), sorted_docs.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    std::unordered_map<std::string, std::pair<std::string, std::uint64_t>> chosen_open;
    for (const auto& [u, doc] : sorted_docs) {
        const std::string ckey = canonical_uri_key(u);
        if (pinned_key && ckey == *pinned_key && u != *pinned_uri) continue;
        const auto cit = chosen_open.find(ckey);
        bool pick = (cit == chosen_open.end());
        if (!pick && !(pinned_key && ckey == *pinned_key)) {
            if (doc->rev != cit->second.second) {
                pick = doc->rev > cit->second.second;
            }
        }
        if (pick) {
            if (const auto prev = canon_to_uri.find(ckey); prev != canon_to_uri.end() && prev->second != u) {
                files.erase(prev->second);
            }
            chosen_open[ckey] = {u, doc->rev};
            canon_to_uri[ckey] = u;
            files[u] = doc->text;
        }
    }
    return files;
}

std::optional<std::string> ident_range_at_pos(const std::string& text, salus::Position pos,
                                                std::string_view name) {
    if (pos.line < 1 || pos.column < 1 || name.empty()) return std::nullopt;
    const auto [col, end_col] = token_span_utf16(text, pos.line, pos.column);
    const auto sep = name.rfind("::");
    const std::size_t disp_len = (sep == std::string_view::npos) ? name.size() : (name.size() - sep - 2);
    const int stop = end_col > col ? end_col : (col + static_cast<int>(disp_len));
    return make_range_json(pos.line - 1, col, stop);
}

std::optional<std::tuple<int, int, int, int>> parse_range_coords(const std::string& range_json) {
    const auto parsed = JsonParser(range_json).parse();
    if (!parsed) return std::nullopt;
    const auto* st = parsed->get("start");
    const auto* en = parsed->get("end");
    if (!st || !en || !st->get("line") || !st->get("character") ||
        !en->get("line") || !en->get("character")) {
        return std::nullopt;
    }
    return std::tuple<int, int, int, int>{
        static_cast<int>(st->get("line")->as_int()),
        static_cast<int>(st->get("character")->as_int()),
        static_cast<int>(en->get("line")->as_int()),
        static_cast<int>(en->get("character")->as_int()),
    };
}

std::string mask_salus_comments_and_strings(std::string_view text) {
    return salus::formatting::mask_non_code(text);
}

template <class Callback>
void scan_masked_occurrences(const std::string& orig, const std::string& masked, const std::string& needle,
                             const Callback& cb) {
    int line_no = 0;
    std::size_t line_start = 0;
    while (line_start <= orig.size()) {
        const auto nl = orig.find('\n', line_start);
        const std::size_t line_len = (nl == std::string::npos) ? (orig.size() - line_start) : (nl - line_start);
        const std::string_view orig_line = std::string_view(orig).substr(line_start, line_len);
        const std::string_view code_line = std::string_view(masked).substr(line_start, line_len);
        std::size_t pos = 0;
        while ((pos = code_line.find(needle, pos)) != std::string_view::npos) {
            cb(line_no, line_start, orig_line, code_line, pos);
            pos += needle.size();
        }
        if (nl == std::string::npos) break;
        line_start = nl + 1;
        ++line_no;
    }
}

bool is_inside_statement_keyword(const std::string& masked, std::size_t abs, std::string_view kw) {
    if (masked.empty()) return false;
    const std::size_t limit = std::min(abs, masked.size());
    const auto semi = limit > 0 ? masked.rfind(';', limit - 1) : std::string::npos;
    std::size_t pos = limit;
    while (true) {
        const std::size_t found = masked.rfind(kw, pos);
        if (found == std::string::npos) return false;
        if (semi != std::string::npos && found < semi) return false;
        const bool left_ok = (found == 0) || !is_ident_char(masked[found - 1]);
        const std::size_t after = found + kw.size();
        const bool right_ok = (after >= masked.size()) || !is_ident_char(masked[after]);
        if (left_ok && right_ok) return true;
        if (found == 0) return false;
        pos = found - 1;
    }
}

std::vector<std::string> find_qualified_member_ranges(const std::string& text, const std::string& alias,
                                                      const std::string& member) {
    std::vector<std::string> ranges;
    if (alias.empty() || member.empty()) return ranges;
    const std::string masked = mask_salus_comments_and_strings(text);
    if (masked.size() != text.size()) return ranges;
    scan_masked_occurrences(text, masked, member,
        [&](int line_no, std::size_t line_start, std::string_view line, std::string_view code_line, std::size_t pos) {
            const bool left_ok = pos == 0 || !is_ident_char(code_line[pos - 1]);
            const bool right_ok =
                pos + member.size() == code_line.size() || !is_ident_char(code_line[pos + member.size()]);
            if (!left_ok || !right_ok) return;
            const std::size_t abs = line_start + pos;
            std::size_t p = abs;
            while (p > 0 && is_ascii_ws(masked[p - 1])) --p;
            if (p < 2 || masked[p - 1] != ':' || masked[p - 2] != ':') return;
            p -= 2;
            while (p > 0 && is_ascii_ws(masked[p - 1])) --p;
            std::size_t qual_end = p;
            std::size_t qual_start = qual_end;
            while (qual_start > 0 && is_ident_char(masked[qual_start - 1])) --qual_start;
            if (qual_end - qual_start != alias.size() ||
                std::string_view(masked).substr(qual_start, alias.size()) != alias)
                return;
            if (preceded_by_member_sep(masked, qual_start)) return;
            if (is_inside_statement_keyword(masked, abs, "import") ||
                is_inside_statement_keyword(masked, abs, "module"))
                return;
            ranges.push_back(make_range_json(line_no, utf8_byte_to_utf16(line, pos),
                                             utf8_byte_to_utf16(line, pos + member.size())));
        });
    return ranges;
}

struct CrossFileSymbol {
    std::string module_name;
    std::string member_name;
    std::string decl_uri;
    std::string decl_range;
    bool is_type = false;
    bool is_generic_type = false;
};

std::optional<CrossFileSymbol> resolve_linked_export_origin(
    LspSession& session, const std::optional<std::filesystem::path>& root,
    const std::string& mod_name, const std::string& member_name,
    std::set<std::string>& visited, const std::string* pinned_uri = nullptr) {
    const auto mod = resolve_imported_module(session, mod_name, root, true, pinned_uri);
    if (!mod || !mod->program || mod->uri.empty()) return std::nullopt;
    const std::string visit_key = canonical_uri_key(mod->uri) + "|" + member_name;
    if (!visited.insert(visit_key).second) return std::nullopt;

    std::optional<salus::Position> found;
    bool is_type = false;
    bool is_generic_type = false;
    for (const auto& fn : mod->program->functions) {
        if (fn.exported && fn.name == member_name) { found = fn.pos; break; }
    }
    if (!found) {
        for (const auto& st : mod->program->structures) {
            if (st.exported && st.name == member_name) {
                found = st.pos;
                is_type = true;
                is_generic_type = st.type_parameter.has_value();
                break;
            }
        }
    }
    if (!found) {
        for (const auto& c : mod->program->constants) {
            if (c.exported && c.name == member_name) { found = c.pos; break; }
        }
    }
    if (found) {
        const auto rng = ident_range_at_pos(mod->text, *found, member_name);
        if (!rng) return std::nullopt;
        return CrossFileSymbol{mod_name, member_name, mod->uri, *rng, is_type, is_generic_type};
    }

    std::optional<std::filesystem::path> mod_root;
    if (const auto mod_path = uri_to_path(mod->uri)) {
        if (const auto proj = resolve_project_for(session, *mod_path); proj && !proj->entry_dir.empty()) {
            mod_root = proj->entry_dir;
        }
    }
    if (!mod_root && root &&
        canonical_uri_key(mod->uri) == normalize_path_key(*root / module_relative_file(mod_name))) {
        mod_root = root;
    }
    if (!mod_root && session.workspace_root &&
        canonical_uri_key(mod->uri) == normalize_path_key(*session.workspace_root / module_relative_file(mod_name))) {
        mod_root = session.workspace_root;
    }
    if (!mod_root) {
        mod_root = module_root_for(session, mod->uri, root ? root : session.workspace_root, pinned_uri);
    }
    for (const auto& imp : mod->program->imports) {
        for (const auto& rx : imp.reexports) {
            if (rx.binding().name == member_name) {
                if (!rx.alias.name.empty()) return std::nullopt;
                return resolve_linked_export_origin(
                    session, mod_root, imp.name, rx.member.name, visited, pinned_uri);
            }
        }
    }
    return std::nullopt;
}

bool import_resolves_to_symbol(LspSession& session, const std::string& file_uri,
                                const std::string& mod_name, const std::string& exported_name,
                                const CrossFileSymbol& xsym, const std::string* pinned_uri = nullptr) {
    if (exported_name != xsym.member_name) return false;
    const std::string* active_pin = pinned_uri ? pinned_uri : &file_uri;
    const auto root = module_root_for(session, file_uri, session.workspace_root, active_pin);
    std::set<std::string> visited;
    const auto origin = resolve_linked_export_origin(session, root, mod_name, exported_name, visited, active_pin);
    return origin && origin->member_name == xsym.member_name &&
           canonical_uri_key(origin->decl_uri) == canonical_uri_key(xsym.decl_uri);
}

std::vector<std::string> find_imported_member_ranges(const std::string& text, const ParsedImports& imports,
                                                     const CrossFileSymbol& xsym, LspSession& session,
                                                     const std::string& file_uri,
                                                     const std::string* pinned_uri = nullptr) {
    std::vector<std::string> ranges;
    for (const auto& [alias, mod] : imports.aliases) {
        if (import_resolves_to_symbol(session, file_uri, mod, xsym.member_name, xsym, pinned_uri)) {
            auto r = find_qualified_member_ranges(text, alias, xsym.member_name);
            ranges.insert(ranges.end(), std::make_move_iterator(r.begin()), std::make_move_iterator(r.end()));
        }
    }
    bool match_bare = false;
    for (const auto& wmod : imports.wildcards) {
        if (import_resolves_to_symbol(session, file_uri, wmod, xsym.member_name, xsym, pinned_uri)) {
            match_bare = true;
            break;
        }
    }
    bool has_selection_pos = false;
    for (const auto& sel : imports.selections) {
        if (import_resolves_to_symbol(session, file_uri, sel.module_name, sel.orig_name, xsym, pinned_uri)) {
            if (sel.member_pos.line > 0) {
                if (const auto r = ident_range_at_pos(text, sel.member_pos, sel.orig_name)) {
                    ranges.push_back(*r);
                    has_selection_pos = true;
                }
            }
            if (!sel.reexported && !sel.has_alias) match_bare = true;
        }
    }
    if (!has_selection_pos && !match_bare) return ranges;

    const std::string masked = mask_salus_comments_and_strings(text);

    if (match_bare) {
        std::set<std::tuple<std::int64_t, std::int64_t, std::int64_t, std::int64_t>> local_occ_ranges;
        if (const auto inspected = JsonParser(inspect_document_json(session, file_uri, text)).parse();
            inspected && inspected->get("occurrences")) {
            for (const auto& occ : inspected->get("occurrences")->as_array()) {
                if (!occ.get("symbol") || !occ.get("symbol")->is_int() || occ.get("symbol")->as_int() < 0)
                    continue;
                const auto* rng = occ.get("range");
                const auto* st = rng ? rng->get("start") : nullptr;
                const auto* en = rng ? rng->get("end") : nullptr;
                if (!st || !en || !st->get("line") || !st->get("character") ||
                    !en->get("line") || !en->get("character"))
                    continue;
                local_occ_ranges.emplace(
                    st->get("line")->as_int(), st->get("character")->as_int(),
                    en->get("line")->as_int(), en->get("character")->as_int());
            }
        }
        scan_masked_occurrences(text, masked, xsym.member_name,
            [&](int line_no, std::size_t line_start, std::string_view line, std::string_view code_line, std::size_t pos) {
                const bool left_ok = pos == 0 || !is_ident_char(code_line[pos - 1]);
                const bool right_ok =
                    pos + xsym.member_name.size() == code_line.size() ||
                    !is_ident_char(code_line[pos + xsym.member_name.size()]);
                if (!left_ok || !right_ok) return;
                const std::size_t abs = line_start + pos;
                if (preceded_by_member_sep(masked, abs)) return;
                if (is_inside_statement_keyword(masked, abs, "import") ||
                    is_inside_statement_keyword(masked, abs, "module"))
                    return;
                if (followed_by_single_colon(masked, abs + xsym.member_name.size())) return;
                const int sc = utf8_byte_to_utf16(line, pos);
                const int ec = utf8_byte_to_utf16(line, pos + xsym.member_name.size());
                if (local_occ_ranges.contains({line_no, sc, line_no, ec})) return;
                ranges.push_back(make_range_json(line_no, sc, ec));
            });
    }
    return ranges;
}

std::string build_workspace_symbols(LspSession& session, const std::string& query) {
    const std::string q_lower = to_lower_ascii(query);
    const auto files = collect_workspace_files(session.workspace_root, session.docs);
    std::vector<std::string> results;
    auto push_sym = [&](const std::string& name, int kind, const std::string& uri, const std::string& text,
                        salus::Position pos) {
        if (!q_lower.empty() && to_lower_ascii(name).find(q_lower) == std::string::npos) return;
        const auto rng = ident_range_at_pos(text, pos, name);
        const std::string range_json = rng ? *rng
                                           : make_range_json(std::max(0, pos.line - 1), std::max(0, pos.column - 1),
                                                             std::max(0, pos.column - 1) + static_cast<int>(name.size()));
        results.push_back("{\"name\":" + salus::editor::json_quoted(name) +
                          ",\"kind\":" + std::to_string(kind) +
                          ",\"location\":{\"uri\":" + salus::editor::json_quoted(uri) +
                          ",\"range\":" + range_json + "}}");
    };
    for (const auto& [uri, text] : files) {
        std::shared_ptr<const salus::Program> prog;
        if (session.docs.contains(uri)) {
            prog = get_parsed_program(session, uri, text);
        } else if (const auto p = uri_to_path(uri)) {
            const std::string key = normalize_path_key(*p);
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(*p, ec);
            if (!ec) {
                if (const auto cit = session.module_cache.find(key);
                    cit != session.module_cache.end() && cit->second.mtime == mtime && cit->second.program) {
                    prog = cit->second.program;
                } else {
                    try {
                        auto parsed = std::make_shared<salus::Program>(salus::parse(text));
                        session.module_cache[key] = LspSession::CachedModule{mtime, text, parsed};
                        prog = std::move(parsed);
                    } catch (...) {
                    }
                }
            }
        }
        if (!prog) {
            try {
                prog = std::make_shared<salus::Program>(salus::parse(text));
            } catch (...) {
            }
        }
        if (prog) {
            for (const auto& fn : prog->functions) push_sym(fn.name, 12, uri, text, fn.pos);
            for (const auto& st : prog->structures) push_sym(st.name, st.variants ? 10 : 23, uri, text, st.pos);
            for (const auto& c : prog->constants) push_sym(c.name, 14, uri, text, c.pos);
        }
    }
    std::string out = "[";
    for (std::size_t i = 0; i < results.size(); ++i) {
        if (i) out.push_back(',');
        out += results[i];
    }
    out.push_back(']');
    return out;
}

std::string build_signature_help(LspSession& session, const std::string& uri, const std::string& text,
                                 std::int64_t line_idx, std::int64_t ch_idx) {
    const std::size_t offset = utf16_pos_to_offset(text, line_idx, ch_idx);

    int depth = 0;
    int active_param = 0;
    std::size_t open_paren = std::string::npos;
    for (std::size_t i = offset; i > 0; --i) {
        const char c = text[i - 1];
        if (c == ')') ++depth;
        else if (c == '(') {
            if (depth == 0) { open_paren = i - 1; break; }
            --depth;
        } else if (c == ',' && depth == 0) {
            ++active_param;
        }
    }
    if (open_paren == std::string::npos) return "null";

    std::size_t end = open_paren;
    while (end > 0 && std::isspace(static_cast<unsigned char>(text[end - 1]))) --end;
    std::size_t start = end;
    while (start > 0 && is_ident_char(text[start - 1])) --start;
    if (start == end) return "null";
    const std::string fn_name = text.substr(start, end - start);

    std::string qualifier;
    if (start >= 2 && text[start - 1] == ':' && text[start - 2] == ':') {
        std::size_t q_end = start - 2;
        std::size_t q_start = q_end;
        while (q_start > 0 && is_ident_char(text[q_start - 1])) --q_start;
        qualifier = text.substr(q_start, q_end - q_start);
    }

    auto format_fn_sig = [&](const salus::Function& fn) -> std::string {
        std::string label = "fn " + fn.name + "(";
        std::string params_json = "[";
        for (std::size_t i = 0; i < fn.params.size(); ++i) {
            if (i) { label += ", "; params_json.push_back(','); }
            const std::string plabel = fn.params[i].name + ": " + fn.params[i].type.name;
            label += plabel;
            params_json += "{\"label\":" + salus::editor::json_quoted(plabel) + "}";
        }
        params_json.push_back(']');
        label += ")";
        if (!fn.result.name.empty() && fn.result.name != "void") label += " -> " + fn.result.name;
        const int clamped = fn.params.empty() ? 0 : std::min<int>(active_param, static_cast<int>(fn.params.size()) - 1);
        return "{\"signatures\":[{\"label\":" + salus::editor::json_quoted(label) +
               ",\"parameters\":" + params_json + "}],\"activeSignature\":0,\"activeParameter\":" +
               std::to_string(clamped) + "}";
    };

    if (!qualifier.empty()) {
        const auto aliases = parse_import_aliases(session, uri, text);
        if (const auto it = aliases.find(qualifier); it != aliases.end()) {
            if (const auto mod = resolve_imported_module(
                    session, it->second, module_root_for(session, uri, session.workspace_root));
                mod && mod->program) {
                for (const auto& fn : mod->program->functions) {
                    if (fn.exported && fn.name == fn_name) return format_fn_sig(fn);
                }
            }
        }
        return "null";
    }

    // Parse current doc (tolerant fallback: strip incomplete current call line if needed)
    if (const auto prog = get_parsed_program(session, uri, text)) {
        for (const auto& fn : prog->functions) {
            if (fn.name == fn_name) return format_fn_sig(fn);
        }
        const auto imports = parse_import_info(session, uri, text);
        const auto root = module_root_for(session, uri, session.workspace_root);
        for (const auto& sel : imports.selections) {
            if (sel.local_name != fn_name) continue;
            if (const auto mod = resolve_imported_module(session, sel.module_name, root); mod && mod->program) {
                for (const auto& fn : mod->program->functions) {
                    if (fn.exported && fn.name == sel.orig_name) return format_fn_sig(fn);
                }
            }
        }
        for (const auto& wmod : imports.wildcards) {
            if (const auto mod = resolve_imported_module(session, wmod, root); mod && mod->program) {
                for (const auto& fn : mod->program->functions) {
                    if (fn.exported && fn.name == fn_name) return format_fn_sig(fn);
                }
            }
        }
    } else {
        // Fallback: scan lines for `fn <fn_name>(` signature when file is mid-edit
        std::size_t pos = 0;
        const std::string needle = "fn " + fn_name + "(";
        while ((pos = text.find(needle, pos)) != std::string::npos) {
            const bool left_ok = pos == 0 || !is_ident_char(text[pos - 1]);
            if (left_ok) {
                const auto close_p = text.find(')', pos + needle.size());
                const auto brace = text.find('{', pos + needle.size());
                if (close_p != std::string::npos && (brace == std::string::npos || close_p < brace)) {
                    const std::string param_str = text.substr(pos + needle.size(), close_p - (pos + needle.size()));
                    std::string ret_str;
                    if (brace != std::string::npos) {
                        ret_str = text.substr(close_p + 1, brace - (close_p + 1));
                        while (!ret_str.empty() && std::isspace(static_cast<unsigned char>(ret_str.back()))) ret_str.pop_back();
                        while (!ret_str.empty() && std::isspace(static_cast<unsigned char>(ret_str.front()))) ret_str.erase(ret_str.begin());
                    }
                    std::string label = "fn " + fn_name + "(" + param_str + ")" + (ret_str.empty() ? "" : " " + ret_str);
                    std::vector<std::string> plist;
                    std::size_t ps = 0;
                    while (ps < param_str.size()) {
                        const auto comma = param_str.find(',', ps);
                        std::string item = param_str.substr(ps, comma == std::string::npos ? std::string::npos : comma - ps);
                        while (!item.empty() && std::isspace(static_cast<unsigned char>(item.front()))) item.erase(item.begin());
                        while (!item.empty() && std::isspace(static_cast<unsigned char>(item.back()))) item.pop_back();
                        if (!item.empty()) plist.push_back(item);
                        if (comma == std::string::npos) break;
                        ps = comma + 1;
                    }
                    std::string params_json = "[";
                    for (std::size_t i = 0; i < plist.size(); ++i) {
                        if (i) params_json.push_back(',');
                        params_json += "{\"label\":" + salus::editor::json_quoted(plist[i]) + "}";
                    }
                    params_json.push_back(']');
                    const int clamped = plist.empty() ? 0 : std::min<int>(active_param, static_cast<int>(plist.size()) - 1);
                    return "{\"signatures\":[{\"label\":" + salus::editor::json_quoted(label) +
                           ",\"parameters\":" + params_json + "}],\"activeSignature\":0,\"activeParameter\":" +
                           std::to_string(clamped) + "}";
                }
            }
            pos += needle.size();
        }
    }
    return "null";
}

bool pos_in_range(std::int64_t line, std::int64_t ch, const Json& range);

std::vector<std::string_view> split_lines_view(std::string_view text) {
    std::vector<std::string_view> lines;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const auto nl = text.find('\n', pos);
        if (nl == std::string_view::npos) {
            std::string_view s = text.substr(pos);
            if (!s.empty() && s.back() == '\r') s.remove_suffix(1);
            lines.push_back(s);
            break;
        }
        std::string_view s = text.substr(pos, nl - pos);
        if (!s.empty() && s.back() == '\r') s.remove_suffix(1);
        lines.push_back(s);
        pos = nl + 1;
    }
    return lines;
}

std::string build_inlay_hints(LspSession& session, const std::string& uri, const std::string& text, const Json* range_json) {
    const auto inspected = JsonParser(inspect_document_json(session, uri, text)).parse();
    if (!inspected || !inspected->get("symbols")) return "[]";
    const auto lines = split_lines_view(text);
    const auto& syms = inspected->get("symbols")->as_array();
    std::set<std::pair<std::int64_t, std::int64_t>> seen;
    std::vector<std::string> hints;
    for (const auto& sym : syms) {
        if (!sym.get("kind") || sym.get("kind")->as_int() != 13) continue;
        if (!sym.get("detail") || !sym.get("detail")->is_string()) continue;
        const std::string& detail = sym.get("detail")->as_string();
        if (!detail.starts_with("let ") && !detail.starts_with("var ")) continue;
        const auto colon = detail.find(": ");
        if (colon == std::string::npos) continue;
        const std::string type_str = detail.substr(colon + 2);
        if (type_str.empty() || type_str.find("<error>") != std::string::npos || type_str == "<unknown>") continue;

        const auto* sel = sym.get("selectionRange");
        const auto* end_pos = sel ? sel->get("end") : nullptr;
        if (!end_pos) continue;
        const auto line = end_pos->get("line") ? end_pos->get("line")->as_int(-1) : -1;
        const auto ch = end_pos->get("character") ? end_pos->get("character")->as_int(-1) : -1;
        if (line < 0 || ch < 0 || static_cast<std::size_t>(line) >= lines.size()) continue;
        if (range_json && !pos_in_range(line, ch, *range_json)) continue;

        const std::string_view line_text = lines[static_cast<std::size_t>(line)];
        std::size_t after = utf16_to_utf8_byte(line_text, ch);
        while (after < line_text.size() && (line_text[after] == ' ' || line_text[after] == '\t')) ++after;
        if (after < line_text.size() && line_text[after] == ':') continue;
        if (!seen.emplace(line, ch).second) continue;

        hints.push_back("{\"position\":{\"line\":" + std::to_string(line) + ",\"character\":" +
                        std::to_string(ch) + "},\"label\":" + salus::editor::json_quoted(": " + type_str) +
                        ",\"kind\":1,\"paddingLeft\":false,\"paddingRight\":false}");
    }
    std::string out = "[";
    for (std::size_t i = 0; i < hints.size(); ++i) {
        if (i) out.push_back(',');
        out += hints[i];
    }
    out.push_back(']');
    return out;
}

std::string build_semantic_tokens(LspSession& session, const std::string& uri, const std::string& text) {
    const auto inspected = JsonParser(inspect_document_json(session, uri, text)).parse();
    if (!inspected || !inspected->get("occurrences") || !inspected->get("symbols")) return "{\"data\":[]}";
    const auto& syms = inspected->get("symbols")->as_array();
    const auto& occs = inspected->get("occurrences")->as_array();

    // Compute line start byte offsets for mapping occurrences to unsafe { ... } spans.
    std::vector<std::size_t> line_starts{0};
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\n') line_starts.push_back(i + 1);
    }
    const auto lines = split_lines_view(text);
    const std::string masked = mask_salus_comments_and_strings(text);
    std::vector<std::pair<std::size_t, std::size_t>> unsafe_spans;
    for (std::size_t pos = 0; (pos = masked.find("unsafe", pos)) != std::string::npos;) {
        const bool left_ok = pos == 0 || !is_ident_char(masked[pos - 1]);
        const bool right_ok = pos + 6 >= masked.size() || !is_ident_char(masked[pos + 6]);
        std::size_t brace = pos + 6;
        while (brace < masked.size() &&
               (masked[brace] == ' ' || masked[brace] == '\t' || masked[brace] == '\r' || masked[brace] == '\n')) {
            ++brace;
        }
        if (left_ok && right_ok && brace < masked.size() && masked[brace] == '{') {
            int depth = 0;
            std::size_t end_b = brace;
            for (; end_b < masked.size(); ++end_b) {
                if (masked[end_b] == '{') ++depth;
                else if (masked[end_b] == '}' && --depth == 0) {
                    ++end_b;
                    break;
                }
            }
            unsafe_spans.emplace_back(pos, end_b);
        }
        pos += 6;
    }

    auto inside_unsafe = [&](std::int64_t line, std::int64_t ch) {
        if (unsafe_spans.empty() || line < 0 || static_cast<std::size_t>(line) >= line_starts.size()) return false;
        const std::size_t abs_off =
            line_starts[static_cast<std::size_t>(line)] + utf16_to_utf8_byte(lines[static_cast<std::size_t>(line)], ch);
        for (const auto& [s, e] : unsafe_spans) {
            if (abs_off >= s && abs_off < e) return true;
        }
        return false;
    };

    auto apply_domain_mods = [](std::string_view type_hint, unsigned& mods, bool is_fn) {
        if (type_hint.find("Phi<") != std::string_view::npos || type_hint.find("PatientId") != std::string_view::npos) {
            mods |= (1u << 3); // phi
        }
        auto is_ident_char = [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        };
        std::string_view unit_view = type_hint;
        if (is_fn) {
            const auto arrow = type_hint.rfind(" -> ");
            unit_view = (arrow != std::string_view::npos) ? type_hint.substr(arrow + 4) : std::string_view{};
        } else {
            const auto colon = type_hint.find(": ");
            if (colon != std::string_view::npos) unit_view = type_hint.substr(colon + 2);
        }
        for (const std::string_view prefix : {"f64[", "f32[", "i32[", "i64["}) {
            std::size_t pos = 0;
            while ((pos = unit_view.find(prefix, pos)) != std::string_view::npos) {
                if (pos == 0 || !is_ident_char(unit_view[pos - 1])) {
                    std::size_t cur = pos + prefix.size();
                    int depth = 1;
                    bool has_semi = false;
                    while (cur < unit_view.size() && depth > 0) {
                        const char c = unit_view[cur];
                        if (c == '[') ++depth;
                        else if (c == ']') --depth;
                        else if (c == ';') {
                            has_semi = true;
                            break;
                        }
                        ++cur;
                    }
                    const std::size_t inner_len =
                        cur > pos + prefix.size() ? cur - (pos + prefix.size()) - 1 : 0;
                    if (depth == 0 && !has_semi && inner_len > 0) {
                        mods |= (1u << 4); // unit
                        break;
                    }
                }
                pos += prefix.size();
            }
            if (mods & (1u << 4)) break;
        }
    };

    struct TokEntry {
        std::int64_t line;
        std::int64_t start;
        std::int64_t len;
        int type;
        unsigned mods;
    };
    std::vector<TokEntry> tokens;

    for (const auto& occ : occs) {
        const auto* rng = occ.get("range");
        if (!rng) continue;
        const auto* st = rng->get("start");
        const auto* en = rng->get("end");
        if (!st || !en) continue;
        const auto sl = st->get("line") ? st->get("line")->as_int(-1) : -1;
        const auto sc = st->get("character") ? st->get("character")->as_int(-1) : -1;
        const auto el = en->get("line") ? en->get("line")->as_int(-1) : -1;
        const auto ec = en->get("character") ? en->get("character")->as_int(-1) : -1;
        if (sl < 0 || sc < 0 || sl != el || ec <= sc) continue;

        int type = -1;
        unsigned mods = 0;
        const std::string occ_detail =
            (occ.get("detail") && occ.get("detail")->is_string()) ? occ.get("detail")->as_string() : std::string{};
        if (occ.get("symbol") && occ.get("symbol")->is_int()) {
            const auto idx = static_cast<std::size_t>(occ.get("symbol")->as_int(-1));
            if (idx >= syms.size()) continue;
            const auto& sym = syms[idx];
            const auto kind = sym.get("kind") ? sym.get("kind")->as_int(0) : 0;
            const std::string sym_detail =
                (sym.get("detail") && sym.get("detail")->is_string()) ? sym.get("detail")->as_string() : std::string{};
            switch (kind) {
            case 12: type = 0; break; // function
            case 23: type = 1; break; // struct
            case 10: type = 2; break; // enum
            case 22: type = 3; break; // enumMember
            case 8:  type = 4; break; // property
            case 14: type = 5; mods |= (1u << 1); break; // variable (const) + readonly
            case 13:
                if (sym_detail.starts_with("var ")) { type = 5; mods |= (1u << 2); }
                else if (sym_detail.starts_with("let ")) { type = 5; mods |= (1u << 1); }
                else { type = 6; mods |= (1u << 1); }
                break;
            default: continue;
            }
            if (occ.get("declaration") && occ.get("declaration")->as_bool(false)) mods |= (1u << 0);
            const bool is_fn = (type == 0);
            apply_domain_mods(sym_detail, mods, is_fn);
            apply_domain_mods(occ_detail, mods, is_fn);
        } else if (occ.get("definition") || occ_detail.find(" -> ") != std::string::npos) {
            const bool is_ext_fn = occ_detail.find(" -> ") != std::string::npos ||
                                   occ_detail.starts_with("fn ") ||
                                   occ_detail.starts_with("async fn ");
            if (is_ext_fn) {
                type = 0; // external function / method call
            } else if (occ_detail.starts_with("const ")) {
                type = 5; // imported constant (variable + readonly)
                mods |= (1u << 1);
            } else if (occ_detail.find(": ") != std::string::npos) {
                type = 4; // imported field / property
            } else {
                type = 1; // imported type
            }
            apply_domain_mods(occ_detail, mods, is_ext_fn);
        } else {
            continue;
        }
        if (inside_unsafe(sl, sc)) mods |= (1u << 5);
        tokens.push_back({sl, sc, ec - sc, type, mods});
    }

    std::sort(tokens.begin(), tokens.end(), [](const TokEntry& a, const TokEntry& b) {
        if (a.line != b.line) return a.line < b.line;
        if (a.start != b.start) return a.start < b.start;
        return a.len > b.len;
    });

    std::ostringstream os;
    os << "{\"data\":[";
    bool first = true;
    std::int64_t prev_line = 0;
    std::int64_t prev_start = 0;
    std::int64_t last_line = -1;
    std::int64_t last_end = -1;
    for (const auto& tok : tokens) {
        if (tok.line == last_line && tok.start < last_end) continue;
        const std::int64_t d_line = tok.line - prev_line;
        const std::int64_t d_start = d_line == 0 ? (tok.start - prev_start) : tok.start;
        if (!first) os << ',';
        first = false;
        os << d_line << ',' << d_start << ',' << tok.len << ',' << tok.type << ',' << tok.mods;
        prev_line = tok.line;
        prev_start = tok.start;
        last_line = tok.line;
        last_end = tok.start + tok.len;
    }
    os << "]}";
    return os.str();
}

std::optional<std::string> bare_ident_at(const std::string& text, std::int64_t line_idx,
                                          std::int64_t ch_idx, const std::string* masked_text = nullptr,
                                          bool* in_import_stmt = nullptr) {
    if (in_import_stmt) *in_import_stmt = false;
    const std::string line = line_at(text, line_idx);
    if (line.empty() || ch_idx < 0) return std::nullopt;
    const std::string owned_masked = masked_text ? std::string{} : mask_salus_comments_and_strings(text);
    const std::string& masked = masked_text ? *masked_text : owned_masked;
    const std::string mline = line_at(masked, line_idx);
    if (mline.size() != line.size()) return std::nullopt;
    std::size_t col = std::min<std::size_t>(utf16_to_utf8_byte(line, ch_idx), line.size());
    if (col == line.size() && col > 0) --col;
    if (!is_ident_char(mline[col])) {
        if (col > 0 && is_ident_char(mline[col - 1])) --col;
        else return std::nullopt;
    }
    std::size_t start = col;
    while (start > 0 && is_ident_char(mline[start - 1])) --start;
    std::size_t end = col;
    while (end < mline.size() && is_ident_char(mline[end])) ++end;
    if (end <= start) return std::nullopt;
    std::size_t line_abs = 0;
    for (std::int64_t l = 0; l < line_idx && line_abs < masked.size(); ++l) {
        const auto nl = masked.find('\n', line_abs);
        if (nl == std::string::npos) {
            line_abs = masked.size();
            break;
        }
        line_abs = nl + 1;
    }
    const std::size_t abs_start = std::min(line_abs + start, masked.size());
    if (preceded_by_member_sep(masked, abs_start)) return std::nullopt;
    const std::size_t abs_end = std::min(line_abs + end, masked.size());
    if (followed_by_single_colon(masked, abs_end)) return std::nullopt;
    if (in_import_stmt) {
        if (is_inside_statement_keyword(masked, abs_start, "import") ||
            is_inside_statement_keyword(masked, abs_start, "module")) {
            *in_import_stmt = true;
        }
    }
    return mline.substr(start, end - start);
}

std::optional<CrossFileSymbol> resolve_cross_file_symbol(
    LspSession& session, const std::string& uri, const std::string& text,
    std::int64_t line_idx, std::int64_t ch_idx) {
    const auto root = module_root_for(session, uri, session.workspace_root, &uri);
    const auto imports = parse_import_info(session, uri, text, &uri);
    const std::string masked = mask_salus_comments_and_strings(text);
    auto match_exported = [&](const std::string& mod_name, const std::string& member_name)
        -> std::optional<CrossFileSymbol> {
        std::set<std::string> visited;
        return resolve_linked_export_origin(session, root, mod_name, member_name, visited, &uri);
    };

    // Case 1: cursor on qualified `<alias>::<member>`
    if (const auto qual = qualified_ident_at(text, line_idx, ch_idx, &masked)) {
        if (const auto it = imports.aliases.find(qual->first); it != imports.aliases.end()) {
            if (auto sym = match_exported(it->second, qual->second)) return sym;
        }
    }
    // Case 1a: cursor directly on a parsed import selection member (or its explicit alias)
    for (const auto& sel : imports.selections) {
        if (sel.has_alias && sel.alias_pos.line > 0) {
            if (const auto arng = ident_range_at_pos(text, sel.alias_pos, sel.local_name)) {
                if (const auto parsed_arng = JsonParser(*arng).parse();
                    parsed_arng && pos_in_range(line_idx, ch_idx, *parsed_arng)) {
                    return std::nullopt;
                }
            }
        }
        if (sel.member_pos.line > 0) {
            if (const auto mrng = ident_range_at_pos(text, sel.member_pos, sel.orig_name)) {
                if (const auto parsed_mrng = JsonParser(*mrng).parse();
                    parsed_mrng && pos_in_range(line_idx, ch_idx, *parsed_mrng)) {
                    return match_exported(sel.module_name, sel.orig_name);
                }
            }
        }
    }
    // Case 1b: cursor on a bare unaliased selective / dotted-member / wildcard identifier in code
    bool in_import_stmt = false;
    if (const auto ident = bare_ident_at(text, line_idx, ch_idx, &masked, &in_import_stmt);
        ident && !in_import_stmt) {
        for (const auto& sel : imports.selections) {
            if (!sel.reexported && !sel.has_alias && sel.local_name == *ident) {
                if (auto sym = match_exported(sel.module_name, sel.orig_name)) return sym;
            }
        }
        for (const auto& wmod : imports.wildcards) {
            if (auto sym = match_exported(wmod, *ident)) return sym;
        }
    }
    // Case 2: cursor on an exported declaration in the current file
    if (const auto prog = get_parsed_program(session, uri, text)) {
        if (prog->module_name.empty()) return std::nullopt;
        const int target_line = static_cast<int>(line_idx) + 1;
        auto match_decl = [&](const std::string& name, salus::Position pos,
                              bool is_type, bool is_generic_type = false) -> std::optional<CrossFileSymbol> {
            if (pos.line != target_line) return std::nullopt;
            const auto rng = ident_range_at_pos(text, pos, name);
            if (!rng) return std::nullopt;
            // Require cursor column to actually fall within the declaration identifier, not a parameter on the same line.
            const auto parsed_rng = JsonParser(*rng).parse();
            if (!parsed_rng || !pos_in_range(line_idx, ch_idx, *parsed_rng)) return std::nullopt;
            return CrossFileSymbol{prog->module_name, name, uri, *rng, is_type, is_generic_type};
        };
        for (const auto& fn : prog->functions) {
            if (fn.exported) if (auto r = match_decl(fn.name, fn.pos, false)) return r;
        }
        for (const auto& st : prog->structures) {
            if (st.exported) if (auto r = match_decl(st.name, st.pos, true, st.type_parameter.has_value())) return r;
        }
        for (const auto& c : prog->constants) {
            if (c.exported) if (auto r = match_decl(c.name, c.pos, false)) return r;
        }
    }
    return std::nullopt;
}

bool pos_in_range(std::int64_t line, std::int64_t ch, const Json& range) {
    const auto* st = range.get("start");
    const auto* en = range.get("end");
    if (!st || !en) return false;
    const auto sl = st->get("line") ? st->get("line")->as_int() : 0;
    const auto sc = st->get("character") ? st->get("character")->as_int() : 0;
    const auto el = en->get("line") ? en->get("line")->as_int() : 0;
    const auto ec = en->get("character") ? en->get("character")->as_int() : 0;
    if (line < sl || line > el) return false;
    if (line == sl && ch < sc) return false;
    if (line == el && ch > ec) return false;
    return true;
}

template <class Emit>
void collect_decl_file_occurrences(LspSession& session, const CrossFileSymbol& xsym,
                                   const std::map<std::string, std::string>* ws_files,
                                   bool include_decl, Emit&& emit,
                                   const std::string* pinned_uri = nullptr) {
    std::string loaded_decl_text;
    const std::string* decl_text = nullptr;
    std::string inspect_uri = xsym.decl_uri;
    const std::string decl_key = canonical_uri_key(xsym.decl_uri);
    if (const auto exact = session.docs.find(xsym.decl_uri); exact != session.docs.end()) {
        decl_text = &exact->second.text;
        inspect_uri = exact->first;
    } else if (const auto* best_doc = find_canonical_open_doc(session, decl_key, pinned_uri)) {
        decl_text = &best_doc->second.text;
        inspect_uri = best_doc->first;
    } else if (ws_files) {
        if (const auto ws_it = ws_files->find(xsym.decl_uri); ws_it != ws_files->end()) {
            decl_text = &ws_it->second;
        } else {
            for (const auto& [wu, wtext] : *ws_files) {
                if (canonical_uri_key(wu) == decl_key) {
                    decl_text = &wtext;
                    inspect_uri = wu;
                    break;
                }
            }
        }
    }
    if (!decl_text) {
        if (const auto p = uri_to_path(xsym.decl_uri)) {
            if (const auto disk_text = salus::cli::read_file(p->string())) {
                loaded_decl_text = *disk_text;
                decl_text = &loaded_decl_text;
            }
        }
    }
    if (!decl_text) return;
    const auto decl_coords = parse_range_coords(xsym.decl_range);
    if (!decl_coords) return;
    const auto [dsl, dsc, del, dec] = *decl_coords;
    const auto decl_inspected = JsonParser(inspect_document_json(session, inspect_uri, *decl_text)).parse();
    if (!decl_inspected || !decl_inspected->get("occurrences") || !decl_inspected->get("symbols")) return;
    const auto& occs = decl_inspected->get("occurrences")->as_array();
    const auto& syms = decl_inspected->get("symbols")->as_array();
    std::optional<std::int64_t> decl_sym;
    for (const auto& occ : occs) {
        const auto* rng = occ.get("range");
        if (!rng || !pos_in_range(dsl, dsc, *rng)) continue;
        if (occ.get("symbol") && occ.get("symbol")->is_int() && occ.get("symbol")->as_int() >= 0) {
            decl_sym = occ.get("symbol")->as_int();
            break;
        }
    }
    if (!decl_sym) return;
    if (include_decl && static_cast<std::size_t>(*decl_sym) < syms.size() &&
        syms[static_cast<std::size_t>(*decl_sym)].get("selectionRange")) {
        emit(inspect_uri, json_serialize(*syms[static_cast<std::size_t>(*decl_sym)].get("selectionRange")));
    }
    for (const auto& occ : occs) {
        if (!occ.get("symbol") || !occ.get("symbol")->is_int() || occ.get("symbol")->as_int() != *decl_sym)
            continue;
        const auto* rng = occ.get("range");
        if (!rng) continue;
        const std::string rs = json_serialize(*rng);
        if (!include_decl && parse_range_coords(rs) == decl_coords) continue;
        emit(inspect_uri, rs);
    }
}

bool apply_content_change(std::string& text, const Json& change) {
    const Json* text_val = change.get("text");
    if (!text_val || !text_val->is_string()) return false;
    const std::string& replacement = text_val->as_string();
    const Json* range = change.get("range");
    if (!range || !range->is_object()) {
        text = replacement;
        return true;
    }
    const Json* st = range->get("start");
    const Json* en = range->get("end");
    if (!st || !en) {
        text = replacement;
        return true;
    }
    const std::int64_t sl = st->get("line") ? st->get("line")->as_int() : 0;
    const std::int64_t sc = st->get("character") ? st->get("character")->as_int() : 0;
    const std::int64_t el = en->get("line") ? en->get("line")->as_int() : sl;
    const std::int64_t ec = en->get("character") ? en->get("character")->as_int() : sc;
    const std::size_t start_off = utf16_pos_to_offset(text, sl, sc);
    const std::size_t end_off = std::max(start_off, utf16_pos_to_offset(text, el, ec));
    text.replace(start_off, end_off - start_off, replacement);
    return true;
}

std::string build_hierarchical_symbols_json(const Json::Array& syms) {
    std::vector<Json::Object> nodes(syms.size());
    std::vector<std::vector<std::size_t>> children_of(syms.size());
    std::vector<std::size_t> roots;
    for (std::size_t i = 0; i < syms.size(); ++i) {
        for (const auto& [k, v] : syms[i].as_object()) {
            if (k != "parent") nodes[i].insert_or_assign(k, v);
        }
        const Json* p = syms[i].get("parent");
        if (p && p->is_int() && p->as_int() >= 0 && static_cast<std::size_t>(p->as_int()) < syms.size()) {
            children_of[static_cast<std::size_t>(p->as_int())].push_back(i);
        } else {
            roots.push_back(i);
        }
    }
    std::function<Json(std::size_t)> build = [&](std::size_t idx) -> Json {
        Json::Object obj = nodes[idx];
        if (!children_of[idx].empty()) {
            Json::Array kids;
            kids.reserve(children_of[idx].size());
            for (const std::size_t child : children_of[idx]) kids.push_back(build(child));
            obj.insert_or_assign("children", Json{std::move(kids)});
        }
        return Json{std::move(obj)};
    };
    Json::Array out;
    out.reserve(roots.size());
    for (const std::size_t r : roots) out.push_back(build(r));
    return json_serialize(Json{std::move(out)});
}

LspRange make_lsp_range(const std::string& text, const salus::Position& pos) {
    const int line = std::max(0, pos.line - 1);
    const auto [start_col, end_col] = token_span_utf16(text, pos.line, pos.column);
    return {line, start_col, line, end_col};
}

LspRange import_name_range(const std::string& text, const salus::Import& imp) {
    const LspRange start_rng = make_lsp_range(text, imp.pos);
    const salus::Position& end_pos = imp.member_pos.line > 0 ? imp.member_pos : imp.pos;
    const LspRange end_rng = make_lsp_range(text, end_pos);
    return {start_rng.start_line, start_rng.start_char, end_rng.end_line, end_rng.end_char};
}

LspRange find_import_summary_range(const std::string& text, const std::shared_ptr<const salus::Program>& prog,
                                   const std::optional<std::filesystem::path>& root,
                                   const std::string& foreign_path) {
    if (!prog || prog->imports.empty()) return {};
    std::string wanted;
    if (root && !root->empty() && !foreign_path.empty()) {
        const std::filesystem::path fp(foreign_path);
        std::filesystem::path rel = fp.lexically_relative(*root);
        if (rel.empty() || rel.generic_string().starts_with("..")) {
            const std::filesystem::path norm_fp(normalize_path_key(fp));
            const std::filesystem::path norm_root(normalize_path_key(*root));
            rel = norm_fp.lexically_relative(norm_root);
        }
        std::string rel_s = rel.generic_string();
        if (!rel_s.empty() && !rel_s.starts_with("..") && rel_s.ends_with(".sal")) {
            rel_s.resize(rel_s.size() - 4);
            std::replace(rel_s.begin(), rel_s.end(), '/', '.');
            wanted = std::move(rel_s);
        }
    }
    const salus::Import* matched = nullptr;
    if (!wanted.empty()) {
        for (const auto& imp : prog->imports) {
            if (imp.name == wanted) {
                matched = &imp;
                break;
            }
        }
    }
    if (!matched) matched = &prog->imports.front();
    return import_name_range(text, *matched);
}

std::string relative_display_path(const std::optional<std::filesystem::path>& root,
                                  const std::optional<std::filesystem::path>& workspace_root,
                                  const std::string& foreign_path) {
    const std::filesystem::path fp(foreign_path);
    const std::optional<std::filesystem::path>& base = workspace_root ? workspace_root : root;
    if (base && !base->empty()) {
        std::filesystem::path rel = fp.lexically_relative(*base);
        if (rel.empty() || rel.generic_string().starts_with("..")) {
            const std::filesystem::path norm_fp(normalize_path_key(fp));
            const std::filesystem::path norm_base(normalize_path_key(*base));
            rel = norm_fp.lexically_relative(norm_base);
        }
        if (!rel.empty() && !rel.generic_string().starts_with("..")) {
            return rel.generic_string();
        }
    }
    return foreign_path;
}

void publish_diagnostics_for_uri(std::ostream& out, const std::string& target_uri,
                                 const std::vector<LspDiagnostic>& list) {
    std::ostringstream payload;
    payload << "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":"
            << salus::editor::json_quoted(target_uri) << ",\"diagnostics\":[";
    bool first = true;
    for (const auto& d : list) {
        if (!first) payload << ',';
        first = false;
        payload << "{\"range\":{\"start\":{\"line\":" << d.range.start_line
                << ",\"character\":" << d.range.start_char
                << "},\"end\":{\"line\":" << d.range.end_line
                << ",\"character\":" << d.range.end_char
                << "}},\"severity\":1,\"code\":" << salus::editor::json_quoted(d.code)
                << ",\"source\":\"Salus\",\"message\":" << salus::editor::json_quoted(d.message);
        if (!d.related.empty()) {
            payload << ",\"relatedInformation\":[";
            for (std::size_t i = 0; i < d.related.size(); ++i) {
                if (i) payload << ',';
                const auto& r = d.related[i];
                payload << "{\"location\":{\"uri\":" << salus::editor::json_quoted(r.uri)
                        << ",\"range\":{\"start\":{\"line\":" << r.range.start_line
                        << ",\"character\":" << r.range.start_char
                        << "},\"end\":{\"line\":" << r.range.end_line
                        << ",\"character\":" << r.range.end_char
                        << "}}},\"message\":" << salus::editor::json_quoted(r.message) << "}";
            }
            payload << ']';
        }
        payload << '}';
    }
    payload << "]}}";
    send_lsp_message(out, payload.str());
}

void republish_merged_diagnostics(std::ostream& out, LspSession& session, const std::string& target_uri) {
    std::vector<LspDiagnostic> merged;
    auto push_unique = [&](const LspDiagnostic& diag) {
        for (const auto& existing : merged) {
            if (existing.range == diag.range && existing.code == diag.code && existing.message == diag.message) {
                return;
            }
        }
        merged.push_back(diag);
    };
    for (const auto& [doc_uri, doc] : session.docs) {
        if (same_document_uri(doc_uri, target_uri)) {
            for (const auto& item : doc.own_diags) push_unique(item);
        }
    }
    for (const auto& [other_uri, other_doc] : session.docs) {
        if (same_document_uri(other_uri, target_uri)) continue;
        for (const auto& [f_uri, list] : other_doc.foreign_diags) {
            if (same_document_uri(f_uri, target_uri)) {
                for (const auto& item : list) push_unique(item);
            }
        }
    }
    publish_diagnostics_for_uri(out, target_uri, merged);
}

void publish_diagnostics(std::ostream& out, LspSession& session, const std::string& uri,
                         bool refresh_importers = true) {
    const auto doc_it = session.docs.find(uri);
    if (doc_it == session.docs.end()) return;
    LspSession::CachedDoc& doc = doc_it->second;
    const std::string& text = doc.text;

    if (!session.lint_enabled) {
        const auto old_foreign = std::move(doc.published_foreign_uris);
        doc.own_diags.clear();
        doc.foreign_diags.clear();
        doc.imported_uris.clear();
        doc.published_foreign_uris.clear();
        republish_merged_diagnostics(out, session, uri);
        for (const auto& old_uri : old_foreign) {
            republish_merged_diagnostics(out, session, old_uri);
        }
        return;
    }

    const auto root = module_root_for(session, uri, session.workspace_root);
    const std::string label = uri_to_path(uri) ? uri_to_path(uri)->string() : uri;
    const auto reader = make_doc_reader(session);

    std::vector<salus::Diagnostic> diags;
    std::vector<salus::modules::File> files{{label, text, {}}};
    try {
        salus::Program program = salus::parse_for_check(text, diags, session.lint_max_errors);
        if (diags.empty()) {
            try {
                salus::modules::link(program, root, files, reader);
            } catch (const salus::Diagnostic& d) {
                diags.push_back(d);
            }
            if (diags.empty()) {
                bool require_main = session.lint_require_main;
                if (require_main) {
                    if (const auto p = uri_to_path(uri)) {
                        if (const auto proj = resolve_project_for(session, *p)) {
                            if (!proj->entry_file_key.empty() && normalize_path_key(*p) != proj->entry_file_key) {
                                require_main = false;
                            }
                        }
                    }
                }
                salus::detail::collect_diagnostics(program, require_main, session.lint_max_errors, diags, false);
            }
            auto cached_prog = std::make_shared<salus::Program>(std::move(program));
            auto cached_an = std::make_shared<salus::detail::Analysis>();
            if (salus::detail::analyze_document(*cached_prog, *cached_an) || !cached_an->exprs.empty()) {
                doc.last_good_program = std::move(cached_prog);
                doc.last_good_analysis = std::move(cached_an);
            }
        }
    } catch (const salus::Diagnostic& d) {
        diags.push_back(d);
    } catch (...) {
        // Keep LSP resilient on unexpected internal errors.
    }

    std::set<std::string> next_imported;
    for (std::size_t i = 1; i < files.size(); ++i) {
        if (!files[i].path.empty()) {
            next_imported.insert(resolve_open_or_file_uri(session, std::filesystem::path(files[i].path)));
        }
    }
    doc.imported_uris = std::move(next_imported);

    const auto prog_for_imports = diags.empty() ? nullptr : get_parsed_program(session, uri, text);
    std::vector<LspDiagnostic> root_diags;
    std::map<std::string, std::vector<LspDiagnostic>> foreign_diags;
    for (const auto& d : diags) {
        if (d.pos.file == 0 || d.pos.file >= files.size()) {
            root_diags.push_back(LspDiagnostic{make_lsp_range(text, d.pos), d.code, d.message, {}});
            continue;
        }
        const auto& mod_file = files[d.pos.file];
        const std::string f_uri = mod_file.path.empty()
                                      ? uri
                                      : resolve_open_or_file_uri(session, std::filesystem::path(mod_file.path));
        if (same_document_uri(f_uri, uri)) {
            root_diags.push_back(LspDiagnostic{make_lsp_range(text, d.pos), d.code, d.message, {}});
        } else {
            const LspRange foreign_range = make_lsp_range(mod_file.text, d.pos);
            foreign_diags[f_uri].push_back(LspDiagnostic{foreign_range, d.code, d.message, {}});
            const LspRange summary_range = find_import_summary_range(text, prog_for_imports, root, mod_file.path);
            const std::string display_label = relative_display_path(root, session.workspace_root, mod_file.path);
            const std::string summary_msg = "Error in imported module " + display_label + ":" +
                                            std::to_string(d.pos.line) + ":" + std::to_string(d.pos.column) + ": " +
                                            d.message;
            root_diags.push_back(LspDiagnostic{summary_range,
                                               d.code,
                                               summary_msg,
                                               {LspRelatedInfo{f_uri, foreign_range, d.message}}});
        }
    }

    const auto old_foreign = std::move(doc.published_foreign_uris);
    doc.own_diags = std::move(root_diags);
    doc.foreign_diags = std::move(foreign_diags);

    republish_merged_diagnostics(out, session, uri);
    std::set<std::string> new_foreign;
    for (const auto& [f_uri, unused_list] : doc.foreign_diags) {
        (void)unused_list;
        new_foreign.insert(f_uri);
        republish_merged_diagnostics(out, session, f_uri);
    }
    for (const auto& old_uri : old_foreign) {
        if (!new_foreign.contains(old_uri)) {
            republish_merged_diagnostics(out, session, old_uri);
        }
    }
    doc.published_foreign_uris = std::move(new_foreign);

    if (refresh_importers) {
        std::vector<std::string> importers;
        for (auto& [other_uri, other_doc] : session.docs) {
            if (same_document_uri(other_uri, uri)) continue;
            bool matches = std::any_of(other_doc.imported_uris.begin(), other_doc.imported_uris.end(),
                                       [&](const std::string& iu) { return same_document_uri(iu, uri); });
            for (auto fit = other_doc.foreign_diags.begin(); fit != other_doc.foreign_diags.end();) {
                if (same_document_uri(fit->first, uri)) {
                    fit = other_doc.foreign_diags.erase(fit);
                    matches = true;
                } else {
                    ++fit;
                }
            }
            if (matches) importers.push_back(other_uri);
        }
        for (const auto& imp_uri : importers) {
            publish_diagnostics(out, session, imp_uri, false);
        }
    }
}

std::pair<bool, std::string> normalize_for_source_digest(std::string_view raw) {
    bool has_bom = false;
    if (raw.starts_with("\xEF\xBB\xBF")) {
        has_bom = true;
        raw.remove_prefix(3);
    }
    std::string out;
    out.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\r' && i + 1 < raw.size() && raw[i + 1] == '\n') continue;
        out.push_back(raw[i] == '\r' ? '\n' : raw[i]);
    }
    return {has_bom, std::move(out)};
}

std::string shift_range_json_for_bom(const Json& rng, int shift) {
    if (shift == 0) return json_serialize(rng);
    const auto* st = rng.get("start");
    const auto* en = rng.get("end");
    if (!st || !en) return json_serialize(rng);
    const auto sl = st->get("line") ? st->get("line")->as_int() : 0;
    const auto sc = st->get("character") ? st->get("character")->as_int() : 0;
    const auto el = en->get("line") ? en->get("line")->as_int() : 0;
    const auto ec = en->get("character") ? en->get("character")->as_int() : 0;
    return "{\"start\":{\"line\":" + std::to_string(sl) + ",\"character\":" +
           std::to_string(sl == 0 ? sc + shift : sc) + "},\"end\":{\"line\":" + std::to_string(el) +
           ",\"character\":" + std::to_string(el == 0 ? ec + shift : ec) + "}}";
}

std::optional<std::string> resolve_inspected_external_definition(
    LspSession& session, const std::string& origin_uri, const Json& inspected,
    const Json& occ, bool& suppressed_stale) {
    const auto* def = occ.get("definition");
    const auto* sources = inspected.get("definitionSources");
    if (!def || !sources || !sources->is_object()) return std::nullopt;
    const auto* src_id = def->get("source");
    const auto* rng = def->get("range");
    if (!src_id || !src_id->is_int() || src_id->as_int() <= 0 || !rng || !rng->is_object()) {
        return std::nullopt;
    }
    const auto* src = sources->get(std::to_string(src_id->as_int()));
    if (!src || !src->is_object()) return std::nullopt;
    const std::string rel_path = src->get("path") ? src->get("path")->as_string() : "";
    const std::string expected_sha = src->get("sha256") ? src->get("sha256")->as_string() : "";
    if (rel_path.empty() || expected_sha.empty()) return std::nullopt;

    const auto root = module_root_for(session, origin_uri, session.workspace_root);
    if (!root) return std::nullopt;
    const std::filesystem::path target_path = (*root / std::filesystem::path(rel_path)).lexically_normal();
    const std::string target_key = normalize_path_key(target_path);

    for (const auto& [doc_uri, doc] : session.docs) {
        const auto dp = uri_to_path(doc_uri);
        if (!dp || normalize_path_key(*dp) != target_key) continue;
        const auto [has_bom, normalized] = normalize_for_source_digest(doc.text);
        if (salus::replay::source_digest(normalized) != expected_sha) {
            suppressed_stale = true;
            return std::nullopt;
        }
        return "{\"uri\":" + salus::editor::json_quoted(doc_uri) + ",\"range\":" +
               shift_range_json_for_bom(*rng, has_bom ? 1 : 0) + "}";
    }
    return "{\"uri\":" + salus::editor::json_quoted(path_to_uri(target_path, false)) +
           ",\"range\":" + json_serialize(*rng) + "}";
}

void apply_lsp_config(LspSession& session, const Json* cfg) {
    if (!cfg || !cfg->is_object()) return;
    if (const auto* cm = cfg->get("clientHandlesMissingModuleQuickFix"); cm && cm->is_bool()) {
        session.client_handles_missing_module_quick_fix = cm->as_bool(false);
    }
    if (const auto* lint = cfg->get("lint"); lint && lint->is_object()) {
        if (const auto* en = lint->get("enabled"); en && en->is_bool())
            session.lint_enabled = en->as_bool(true);
        if (const auto* rm = lint->get("requireMain"); rm && rm->is_bool())
            session.lint_require_main = rm->as_bool(false);
        if (const auto* me = lint->get("maxErrors"); me && me->is_int()) {
            const auto n = me->as_int(32);
            session.lint_max_errors = static_cast<std::size_t>(std::clamp<std::int64_t>(n, 1, 128));
        }
    }
    if (const auto* fmt = cfg->get("formatting"); fmt && fmt->is_object()) {
        bool insert_spaces = true;
        if (const auto* ins = fmt->get("insertSpaces"); ins && ins->is_bool())
            insert_spaces = ins->as_bool(true);
        if (!insert_spaces) {
            session.default_indent = "\t";
        } else if (const auto* ts = fmt->get("tabSize"); ts && ts->is_int()) {
            const auto width = ts->as_int(4);
            if (width >= 1 && width <= 16)
                session.default_indent.assign(static_cast<std::size_t>(width), ' ');
        }
    }
}

void refresh_all_open_diagnostics(std::ostream& out, LspSession& session) {
    std::vector<std::string> uris;
    uris.reserve(session.docs.size());
    for (const auto& [u, unused_doc] : session.docs) {
        (void)unused_doc;
        uris.push_back(u);
    }
    std::sort(uris.begin(), uris.end());
    for (const auto& u : uris) {
        publish_diagnostics(out, session, u, false);
    }
}

} // namespace

int run_lsp(std::istream& in, std::ostream& out) {
    LspSession session;
    bool shutdown_requested = false;

    while (const auto raw = read_lsp_message(in)) {
        const auto msg = JsonParser(*raw).parse();
        if (!msg || !msg->is_object()) continue;

        const Json* id = msg->get("id");
        const std::string method = msg->get("method") ? msg->get("method")->as_string() : "";
        const Json* params = msg->get("params");

        if (method == "initialize") {
            if (params) {
                if (params->get("rootUri") && params->get("rootUri")->is_string()) {
                    session.workspace_root = uri_to_path(params->get("rootUri")->as_string());
                } else if (params->get("rootPath") && params->get("rootPath")->is_string()) {
                    session.workspace_root = std::filesystem::path(params->get("rootPath")->as_string());
                }
                if (const auto* caps_obj = params->get("capabilities"); caps_obj && caps_obj->get("textDocument")) {
                    const auto* td_caps = caps_obj->get("textDocument");
                    if (const auto* ds = td_caps->get("documentSymbol");
                        ds && ds->get("hierarchicalDocumentSymbolSupport")) {
                        session.hierarchical_symbols = ds->get("hierarchicalDocumentSymbolSupport")->as_bool(false);
                    }
                }
                apply_lsp_config(session, params->get("initializationOptions"));
            }
            const std::string caps =
                "{\"capabilities\":{\"positionEncoding\":\"utf-16\",\"textDocumentSync\":2,"
                "\"hoverProvider\":true,\"definitionProvider\":true,\"referencesProvider\":true,"
                "\"renameProvider\":{\"prepareProvider\":true},\"codeActionProvider\":true,"
                "\"documentSymbolProvider\":true,\"workspaceSymbolProvider\":true,"
                "\"documentFormattingProvider\":true,\"inlayHintProvider\":true,"
                "\"semanticTokensProvider\":{\"legend\":{\"tokenTypes\":[\"function\",\"struct\",\"enum\","
                "\"enumMember\",\"property\",\"variable\",\"parameter\",\"type\",\"namespace\"],"
                "\"tokenModifiers\":[\"declaration\",\"readonly\",\"mutable\",\"phi\",\"unit\",\"unsafe\"]},"
                "\"full\":true},"
                "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
                "\"completionProvider\":{\"triggerCharacters\":[\".\",\":\",\"\\\"\"]}},"
                "\"serverInfo\":{\"name\":\"salus-lsp\",\"version\":\"" +
                std::string(salus::kSalusVersion) + "\"}}";
            if (id) send_response(out, *id, caps);
        } else if (method == "shutdown") {
            shutdown_requested = true;
            if (id) send_response(out, *id, "null");
        } else if (method == "exit") {
            return shutdown_requested ? 0 : 1;
        } else if (method == "textDocument/didOpen" && params) {
            if (const auto* td = params->get("textDocument")) {
                const std::string uri = td->get("uri") ? td->get("uri")->as_string() : "";
                const std::string text = td->get("text") ? td->get("text")->as_string() : "";
                if (!uri.empty()) {
                    auto& doc = session.docs[uri];
                    doc.text = text;
                    if (td->get("version") && td->get("version")->is_int()) {
                        doc.version = td->get("version")->as_int();
                        doc.has_version = true;
                    }
                    doc.rev = ++session.global_rev;
                    doc.cached_inspect_json.clear();
                    publish_diagnostics(out, session, uri);
                }
            }
        } else if (method == "textDocument/didChange" && params) {
            const auto* td = params->get("textDocument");
            const auto* changes = params->get("contentChanges");
            if (td && changes && changes->is_array() && !changes->as_array().empty()) {
                const std::string uri = td->get("uri") ? td->get("uri")->as_string() : "";
                if (!uri.empty()) {
                    auto& doc = session.docs[uri];
                    for (const auto& ch : changes->as_array()) {
                        apply_content_change(doc.text, ch);
                    }
                    if (td->get("version") && td->get("version")->is_int()) {
                        doc.version = td->get("version")->as_int();
                        doc.has_version = true;
                    }
                    doc.rev = ++session.global_rev;
                    doc.cached_inspect_json.clear();
                    publish_diagnostics(out, session, uri);
                }
            }
        } else if (method == "textDocument/didClose" && params) {
            if (const auto* td = params->get("textDocument")) {
                const std::string uri = td->get("uri") ? td->get("uri")->as_string() : "";
                std::set<std::string> foreign_to_clear;
                if (const auto dit = session.docs.find(uri); dit != session.docs.end()) {
                    foreign_to_clear = std::move(dit->second.published_foreign_uris);
                    session.docs.erase(dit);
                    ++session.global_rev;
                }
                if (!uri.empty()) {
                    republish_merged_diagnostics(out, session, uri);
                }
                for (const auto& f_uri : foreign_to_clear) {
                    republish_merged_diagnostics(out, session, f_uri);
                }
            }
        } else if (method == "textDocument/didSave" && params) {
            session.module_cache.clear();
            session.manifest_cache.clear();
            ++session.global_rev;
            refresh_all_open_diagnostics(out, session);
        } else if (method == "salus/configurationChanged") {
            apply_lsp_config(session, params);
            session.module_cache.clear();
            session.manifest_cache.clear();
            ++session.global_rev;
            refresh_all_open_diagnostics(out, session);
        } else if (method == "salus/lintDocument" && id) {
            std::string result = "null";
            if (params && params->get("uri")) {
                const std::string uri = params->get("uri")->as_string();
                if (session.docs.contains(uri)) {
                    publish_diagnostics(out, session, uri, false);
                    result = "true";
                }
            }
            send_response(out, *id, result);
        } else if (method == "salus/missingModule" && id) {
            std::string result = "null";
            if (params) {
                const std::string uri = params->get("uri") ? params->get("uri")->as_string() : "";
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    const Json* ver = params->get("version");
                    const bool version_ok = !ver || !ver->is_int() || !it->second.has_version ||
                                            it->second.version == ver->as_int();
                    if (version_ok) {
                        const auto inspected =
                            JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                        if (inspected && inspected->get("missingModule") &&
                            !inspected->get("missingModule")->is_null()) {
                            result = json_serialize(*inspected->get("missingModule"));
                        }
                    }
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/documentSymbol" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    const auto inspected = JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                    if (inspected && inspected->get("symbols")) {
                        if (session.hierarchical_symbols) {
                            result = build_hierarchical_symbols_json(inspected->get("symbols")->as_array());
                        } else {
                            result = json_serialize(*inspected->get("symbols"));
                        }
                    }
                }
            }
            send_response(out, *id, result);
        } else if ((method == "textDocument/hover" || method == "textDocument/definition") && id) {
            std::string result = "null";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                bool suppressed_stale_def = false;
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    const auto inspected = JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                    if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                        const auto& syms = inspected->get("symbols")->as_array();
                        for (const auto& occ : inspected->get("occurrences")->as_array()) {
                            const auto* rng = occ.get("range");
                            if (!rng || !pos_in_range(line, ch, *rng)) continue;
                            if (method == "textDocument/hover") {
                                std::string detail;
                                if (occ.get("detail") && occ.get("detail")->is_string()) {
                                    detail = occ.get("detail")->as_string();
                                } else if (occ.get("symbol") && occ.get("symbol")->is_int()) {
                                    const auto idx = static_cast<std::size_t>(occ.get("symbol")->as_int());
                                    if (idx < syms.size() && syms[idx].get("detail"))
                                        detail = syms[idx].get("detail")->as_string();
                                }
                                if (!detail.empty()) {
                                    result = "{\"contents\":{\"kind\":\"markdown\",\"value\":" +
                                             salus::editor::json_quoted("```salus\n" + detail + "\n```") +
                                             "},\"range\":" + json_serialize(*rng) + "}";
                                    break;
                                }
                            } else {
                                if (occ.get("symbol") && occ.get("symbol")->is_int()) {
                                    const auto idx = static_cast<std::size_t>(occ.get("symbol")->as_int());
                                    if (idx < syms.size() && syms[idx].get("selectionRange")) {
                                        result = "{\"uri\":" + salus::editor::json_quoted(uri) +
                                                 ",\"range\":" + json_serialize(*syms[idx].get("selectionRange")) + "}";
                                        break;
                                    }
                                }
                                if (const auto ext = resolve_inspected_external_definition(
                                        session, uri, *inspected, occ, suppressed_stale_def)) {
                                    result = *ext;
                                    break;
                                }
                                if (suppressed_stale_def) break;
                            }
                        }
                    }
                    if (method == "textDocument/definition" && result == "null" && !suppressed_stale_def) {
                        if (const auto cross = resolve_cross_file_definition(session, uri, it->second.text, line, ch)) {
                            result = *cross;
                        }
                    }
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/completion" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    result = build_completions(session, uri, it->second.text, line, ch);
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/references" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                bool include_decl = true;
                if (const auto* ctx = params->get("context"); ctx && ctx->get("includeDeclaration")) {
                    const auto& flag = *ctx->get("includeDeclaration");
                    if (std::holds_alternative<bool>(flag.v)) include_decl = std::get<bool>(flag.v);
                }
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    std::vector<std::string> locs;
                    std::set<std::string> seen_locs;
                    std::unordered_map<std::string, std::string> canon_out_uri;
                    canon_out_uri.emplace(canonical_uri_key(uri), uri);
                    auto add_loc = [&](const std::string& loc_uri, const std::string& range_json) {
                        if (range_json.empty()) return;
                        const std::string ckey = canonical_uri_key(loc_uri);
                        const std::string& out_uri = canon_out_uri.emplace(ckey, loc_uri).first->second;
                        if (out_uri != loc_uri) {
                            const auto a = session.docs.find(out_uri);
                            const auto b = session.docs.find(loc_uri);
                            if (a != session.docs.end() && b != session.docs.end() &&
                                a->second.text != b->second.text)
                                return;
                        }
                        if (const auto coords = parse_range_coords(range_json)) {
                            const auto [sl, sc, el, ec] = *coords;
                            const std::string key = ckey + "|" + std::to_string(sl) + ":" +
                                                    std::to_string(sc) + "-" + std::to_string(el) + ":" +
                                                    std::to_string(ec);
                            if (seen_locs.insert(key).second) {
                                locs.push_back("{\"uri\":" + salus::editor::json_quoted(out_uri) +
                                               ",\"range\":" + make_range_json(sl, sc, el, ec) + "}");
                            }
                            return;
                        }
                        const std::string key = ckey + "|" + range_json;
                        if (seen_locs.insert(key).second) {
                            locs.push_back("{\"uri\":" + salus::editor::json_quoted(out_uri) +
                                           ",\"range\":" + range_json + "}");
                        }
                    };
                    const auto inspected = JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                    std::optional<std::int64_t> target_sym;
                    bool is_top_level_decl = false;
                    std::int64_t xsym_line = line;
                    std::int64_t xsym_ch = ch;
                    if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                        const auto& occs = inspected->get("occurrences")->as_array();
                        const auto& syms = inspected->get("symbols")->as_array();
                        for (const auto& occ : occs) {
                            const auto* rng = occ.get("range");
                            if (!rng || !pos_in_range(line, ch, *rng)) continue;
                            if (occ.get("symbol") && occ.get("symbol")->is_int() &&
                                occ.get("symbol")->as_int() >= 0) {
                                target_sym = occ.get("symbol")->as_int();
                                break;
                            }
                        }
                        if (target_sym && static_cast<std::size_t>(*target_sym) < syms.size()) {
                            const auto& sym = syms[static_cast<std::size_t>(*target_sym)];
                            const auto kind = sym.get("kind") && sym.get("kind")->is_int()
                                ? sym.get("kind")->as_int() : -1;
                            const bool has_parent = (sym.get("parent") != nullptr);
                            is_top_level_decl = !has_parent &&
                                (kind == 10 || kind == 12 || kind == 14 || kind == 23);
                            if (is_top_level_decl && sym.get("selectionRange") && sym.get("selectionRange")->get("start")) {
                                const auto* st = sym.get("selectionRange")->get("start");
                                xsym_line = st->get("line") ? st->get("line")->as_int(line) : line;
                                xsym_ch = st->get("character") ? st->get("character")->as_int(ch) : ch;
                            }
                            const std::string decl_range =
                                sym.get("selectionRange")
                                    ? json_serialize(*sym.get("selectionRange"))
                                    : std::string{};
                            const auto decl_coords = parse_range_coords(decl_range);
                            if (include_decl) add_loc(uri, decl_range);
                            for (const auto& occ : occs) {
                                if (!occ.get("symbol") || !occ.get("symbol")->is_int() ||
                                    occ.get("symbol")->as_int() != *target_sym)
                                    continue;
                                const auto* rng = occ.get("range");
                                if (!rng) continue;
                                const std::string rs = json_serialize(*rng);
                                if (!include_decl &&
                                    (decl_coords ? (parse_range_coords(rs) == decl_coords) : (rs == decl_range)))
                                    continue;
                                add_loc(uri, rs);
                            }
                        }
                    }
                    if (!target_sym || is_top_level_decl) {
                        auto xsym = resolve_cross_file_symbol(session, uri, it->second.text, xsym_line, xsym_ch);
                        if (target_sym && xsym &&
                            canonical_uri_key(xsym->decl_uri) != canonical_uri_key(uri))
                            xsym.reset();
                        if (xsym) {
                            if (include_decl) add_loc(xsym->decl_uri, xsym->decl_range);
                            const auto root = workspace_scan_root(session, uri);
                            const auto ws_files = collect_workspace_files(root, session.docs, &uri);
                            collect_decl_file_occurrences(session, *xsym, &ws_files, include_decl,
                                [&](const std::string& occ_uri, const std::string& r) { add_loc(occ_uri, r); },
                                &uri);
                            for (const auto& [f_uri, f_text] : ws_files) {
                                const auto imports = parse_import_info(session, f_uri, f_text, &uri);
                                for (const auto& r :
                                     find_imported_member_ranges(f_text, imports, *xsym, session, f_uri, &uri)) {
                                    add_loc(f_uri, r);
                                }
                            }
                        }
                    }
                    if (!locs.empty()) {
                        result = "[";
                        for (std::size_t i = 0; i < locs.size(); ++i) {
                            if (i) result.push_back(',');
                            result += locs[i];
                        }
                        result.push_back(']');
                    }
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/prepareRename" && id) {
            std::string result = "null";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    const auto inspected = JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                    if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                        const auto& syms = inspected->get("symbols")->as_array();
                        for (const auto& occ : inspected->get("occurrences")->as_array()) {
                            const auto* rng = occ.get("range");
                            if (!rng || !pos_in_range(line, ch, *rng)) continue;
                            if (occ.get("symbol") && occ.get("symbol")->is_int() &&
                                occ.get("symbol")->as_int() >= 0) {
                                const auto idx = static_cast<std::size_t>(occ.get("symbol")->as_int());
                                if (idx < syms.size() && syms[idx].get("name")) {
                                    result = "{\"range\":" + json_serialize(*rng) +
                                             ",\"placeholder\":" + salus::editor::json_quoted(syms[idx].get("name")->as_string()) + "}";
                                }
                                break;
                            }
                        }
                    }
                    if (result == "null") {
                        if (const auto xsym = resolve_cross_file_symbol(session, uri, it->second.text, line, ch)) {
                            std::string matched_range;
                            const auto imports = parse_import_info(session, uri, it->second.text, &uri);
                            for (const auto& r : find_imported_member_ranges(it->second.text, imports, *xsym,
                                                                             session, uri, &uri)) {
                                if (const auto parsed_rng = JsonParser(r).parse();
                                    parsed_rng && pos_in_range(line, ch, *parsed_rng)) {
                                    matched_range = r;
                                    break;
                                }
                            }
                            if (matched_range.empty() &&
                                canonical_uri_key(uri) == canonical_uri_key(xsym->decl_uri)) {
                                if (const auto parsed_rng = JsonParser(xsym->decl_range).parse();
                                    parsed_rng && pos_in_range(line, ch, *parsed_rng)) {
                                    matched_range = xsym->decl_range;
                                }
                            }
                            if (!matched_range.empty()) {
                                result = "{\"range\":" + matched_range +
                                         ",\"placeholder\":" + salus::editor::json_quoted(xsym->member_name) + "}";
                            }
                        }
                    }
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/rename" && id) {
            std::string result = "null";
            if (params && params->get("textDocument") && params->get("position") && params->get("newName")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const std::string new_name = params->get("newName")->as_string();
                const bool valid_ident = !new_name.empty() &&
                                         (std::isalpha(static_cast<unsigned char>(new_name[0])) || new_name[0] == '_') &&
                                         std::all_of(new_name.begin(), new_name.end(), is_ident_char) &&
                                         !is_reserved_or_unsupported_ident(new_name);
                if (!valid_ident) {
                    send_error(out, *id, -32602, "invalid Salus identifier: " + new_name);
                    continue;
                }
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                        std::map<std::string, std::vector<std::string>> edits_by_uri;
                        std::set<std::string> seen;
                        std::unordered_map<std::string, std::string> canon_out_uri;
                        canon_out_uri.emplace(canonical_uri_key(uri), uri);
                        auto push_edit = [&](const std::string& edit_uri, const std::string& range_json) {
                            if (range_json.empty()) return;
                            const std::string ckey = canonical_uri_key(edit_uri);
                            const std::string& out_uri = canon_out_uri.emplace(ckey, edit_uri).first->second;
                            if (out_uri != edit_uri) {
                                const auto a = session.docs.find(out_uri);
                                const auto b = session.docs.find(edit_uri);
                                if (a != session.docs.end() && b != session.docs.end() &&
                                    a->second.text != b->second.text)
                                    return;
                            }
                            if (const auto coords = parse_range_coords(range_json)) {
                                const auto [sl, sc, el, ec] = *coords;
                                const std::string key = ckey + "|" + std::to_string(sl) + ":" +
                                                        std::to_string(sc) + "-" + std::to_string(el) + ":" +
                                                        std::to_string(ec);
                                if (seen.insert(key).second) {
                                    edits_by_uri[out_uri].push_back(
                                        "{\"range\":" + make_range_json(sl, sc, el, ec) + ",\"newText\":" +
                                        salus::editor::json_quoted(new_name) + "}");
                                }
                                return;
                            }
                            const std::string key = ckey + "|" + range_json;
                            if (seen.insert(key).second) {
                                edits_by_uri[out_uri].push_back(
                                    "{\"range\":" + range_json + ",\"newText\":" +
                                    salus::editor::json_quoted(new_name) + "}");
                            }
                        };
                        const auto inspected = JsonParser(inspect_document_json(session, uri, it->second.text)).parse();
                        std::optional<std::int64_t> target_sym;
                        std::int64_t target_kind = -1;
                        bool is_top_level_decl = false;
                        bool target_generic_type = false;
                        std::int64_t xsym_line = line;
                        std::int64_t xsym_ch = ch;
                        if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                            const auto& occs = inspected->get("occurrences")->as_array();
                            const auto& syms = inspected->get("symbols")->as_array();
                            for (const auto& occ : occs) {
                                const auto* rng = occ.get("range");
                                if (!rng || !pos_in_range(line, ch, *rng)) continue;
                                if (occ.get("symbol") && occ.get("symbol")->is_int() &&
                                    occ.get("symbol")->as_int() >= 0) {
                                    target_sym = occ.get("symbol")->as_int();
                                    break;
                                }
                            }
                            if (target_sym && static_cast<std::size_t>(*target_sym) < syms.size()) {
                                const auto& sym = syms[static_cast<std::size_t>(*target_sym)];
                                const auto* kind_val = sym.get("kind");
                                if (kind_val && kind_val->is_int()) target_kind = kind_val->as_int();
                                const bool has_parent = (sym.get("parent") != nullptr);
                                is_top_level_decl = !has_parent &&
                                    (target_kind == 10 || target_kind == 12 || target_kind == 14 || target_kind == 23);
                                if (is_top_level_decl && sym.get("selectionRange") && sym.get("selectionRange")->get("start")) {
                                    const auto* st = sym.get("selectionRange")->get("start");
                                    xsym_line = st->get("line") ? st->get("line")->as_int(line) : line;
                                    xsym_ch = st->get("character") ? st->get("character")->as_int(ch) : ch;
                                }
                                if (sym.get("detail") && sym.get("detail")->is_string()) {
                                    const std::string& det = sym.get("detail")->as_string();
                                    if ((det.starts_with("struct ") || det.starts_with("enum ")) &&
                                        det.find('<') != std::string::npos) {
                                        target_generic_type = true;
                                    }
                                }
                            }
                        }
                        std::optional<CrossFileSymbol> xsym;
                        if (!target_sym || is_top_level_decl) {
                            xsym = resolve_cross_file_symbol(session, uri, it->second.text, xsym_line, xsym_ch);
                            if (target_sym && xsym &&
                                canonical_uri_key(xsym->decl_uri) != canonical_uri_key(uri))
                                xsym.reset();
                        }
                        if (target_sym && target_kind == 26) {
                            if (salus::is_reserved_type_parameter_name(new_name)) {
                                send_error(out, *id, -32602,
                                           "reserved built-in type name cannot be used for a type parameter: " +
                                               new_name);
                                continue;
                            }
                        } else if ((target_sym && (target_kind == 10 || target_kind == 23)) ||
                                   (xsym && xsym->is_type)) {
                            const bool is_generic = target_generic_type || (xsym && xsym->is_generic_type);
                            const bool bad_name = is_generic
                                ? salus::is_reserved_generic_struct_name(new_name)
                                : salus::is_reserved_builtin_type_name(new_name);
                            if (bad_name) {
                                send_error(out, *id, -32602,
                                           "reserved built-in type name cannot be used for a type declaration: " +
                                               new_name);
                                continue;
                            }
                        }
                        std::optional<std::map<std::string, std::string>> ws_files;
                        auto get_ws_files = [&]() -> const std::map<std::string, std::string>& {
                            if (!ws_files) {
                                const auto root = workspace_scan_root(session, uri);
                                ws_files = collect_workspace_files(root, session.docs, &uri);
                            }
                            return *ws_files;
                        };
                        if (xsym && salus::is_reserved_selection_name(new_name)) {
                            bool illegal_import = false;
                            for (const auto& [f_uri, f_text] : get_ws_files()) {
                                const auto imports = parse_import_info(session, f_uri, f_text, &uri);
                                for (const auto& sel : imports.selections) {
                                    if (import_resolves_to_symbol(session, f_uri, sel.module_name, sel.orig_name,
                                                                  *xsym, &uri) &&
                                        !sel.reexported &&
                                        !sel.has_alias) {
                                        illegal_import = true;
                                        break;
                                    }
                                }
                                if (illegal_import) break;
                                for (const auto& wmod : imports.wildcards) {
                                    if (import_resolves_to_symbol(
                                            session, f_uri, wmod, xsym->member_name, *xsym, &uri)) {
                                        illegal_import = true;
                                        break;
                                    }
                                }
                                if (illegal_import) break;
                            }
                            if (illegal_import) {
                                send_error(out, *id, -32602,
                                           "selected import `" + new_name + "` conflicts with a built-in name");
                                continue;
                            }
                        }
                        if (target_sym && inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                            const auto& occs = inspected->get("occurrences")->as_array();
                            const auto& syms = inspected->get("symbols")->as_array();
                            if (*target_sym >= 0 && static_cast<std::size_t>(*target_sym) < syms.size() &&
                                syms[static_cast<std::size_t>(*target_sym)].get("selectionRange")) {
                                push_edit(uri, json_serialize(*syms[static_cast<std::size_t>(*target_sym)].get("selectionRange")));
                            }
                            for (const auto& occ : occs) {
                                if (!occ.get("symbol") || !occ.get("symbol")->is_int() ||
                                    occ.get("symbol")->as_int() != *target_sym)
                                    continue;
                                if (const auto* rng = occ.get("range")) push_edit(uri, json_serialize(*rng));
                            }
                        }
                        if (xsym) {
                            push_edit(xsym->decl_uri, xsym->decl_range);
                            const auto& files = get_ws_files();
                            collect_decl_file_occurrences(session, *xsym, &files, true,
                                [&](const std::string& occ_uri, const std::string& r) { push_edit(occ_uri, r); },
                                &uri);
                            for (const auto& [f_uri, f_text] : files) {
                                const auto imports = parse_import_info(session, f_uri, f_text, &uri);
                                for (const auto& r :
                                     find_imported_member_ranges(f_text, imports, *xsym, session, f_uri, &uri)) {
                                    push_edit(f_uri, r);
                                }
                            }
                        }
                        if (!edits_by_uri.empty()) {
                            std::string changes = "{";
                            bool first_uri = true;
                            for (const auto& [e_uri, list] : edits_by_uri) {
                                if (!first_uri) changes.push_back(',');
                                first_uri = false;
                                changes += salus::editor::json_quoted(e_uri) + ":[";
                                for (std::size_t i = 0; i < list.size(); ++i) {
                                    if (i) changes.push_back(',');
                                    changes += list[i];
                                }
                                changes.push_back(']');
                            }
                            changes.push_back('}');
                            result = "{\"changes\":" + changes + "}";
                        }
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/codeAction" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    std::vector<std::string> actions;
                    bool missing_module = false;
                    if (const auto* ctx = params->get("context"); ctx && ctx->get("diagnostics") && ctx->get("diagnostics")->is_array()) {
                        for (const auto& d : ctx->get("diagnostics")->as_array()) {
                            const std::string code = d.get("code") ? d.get("code")->as_string() : "";
                            const std::string dmsg = d.get("message") ? d.get("message")->as_string() : "";
                            if (code == "E_SYNTAX" && dmsg.find("module") != std::string::npos) {
                                missing_module = true;
                                break;
                            }
                        }
                    }
                    if (missing_module && !session.client_handles_missing_module_quick_fix) {
                        actions.push_back(
                            "{\"title\":\"Add module declaration\",\"kind\":\"quickfix\",\"isPreferred\":true,"
                            "\"edit\":{\"changes\":{" + salus::editor::json_quoted(uri) +
                            ":[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,\"character\":0}},"
                            "\"newText\":\"module app;\\n\"}]}}}");
                    }
                    try {
                        const std::string formatted =
                            salus::formatting::format(it->second.text, session.default_indent);
                        if (formatted != it->second.text) {
                            const std::size_t line_count =
                                static_cast<std::size_t>(std::count(it->second.text.begin(), it->second.text.end(), '\n')) + 1;
                            actions.push_back(
                                "{\"title\":\"Format Salus document\",\"kind\":\"source.formatDocument\","
                                "\"edit\":{\"changes\":{" + salus::editor::json_quoted(uri) +
                                ":[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":" +
                                std::to_string(line_count) + ",\"character\":0}},\"newText\":" +
                                salus::editor::json_quoted(formatted) + "}]}}}");
                        }
                    } catch (...) {
                    }
                    result = "[";
                    for (std::size_t i = 0; i < actions.size(); ++i) {
                        if (i) result.push_back(',');
                        result += actions[i];
                    }
                    result.push_back(']');
                }
            }
            send_response(out, *id, result);
        } else if (method == "workspace/symbol" && id) {
            const std::string query = (params && params->get("query")) ? params->get("query")->as_string() : "";
            send_response(out, *id, build_workspace_symbols(session, query));
        } else if (method == "textDocument/signatureHelp" && id) {
            std::string result = "null";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    result = build_signature_help(session, uri, it->second.text, line, ch);
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/inlayHint" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    result = build_inlay_hints(session, uri, it->second.text, params->get("range"));
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/semanticTokens/full" && id) {
            std::string result = "{\"data\":[]}";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    result = build_semantic_tokens(session, uri, it->second.text);
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/formatting" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = session.docs.find(uri); it != session.docs.end()) {
                    try {
                        std::string indent = session.default_indent;
                        if (const auto* opts = params->get("options"); opts && opts->is_object()) {
                            const auto* insert_spaces = opts->get("insertSpaces");
                            if (insert_spaces && insert_spaces->is_bool() && !insert_spaces->as_bool()) {
                                indent = "\t";
                            } else if (const auto* tab_size = opts->get("tabSize"); tab_size && tab_size->is_int()) {
                                const auto width = tab_size->as_int();
                                if (width >= 1 && width <= 16) {
                                    indent.assign(static_cast<std::size_t>(width), ' ');
                                }
                            }
                        }
                        const std::string formatted =
                            salus::formatting::format(it->second.text, indent);
                        if (formatted != it->second.text) {
                            const std::size_t line_count =
                                static_cast<std::size_t>(std::count(it->second.text.begin(), it->second.text.end(), '\n')) + 1;
                            result = "[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":" +
                                     std::to_string(line_count) + ",\"character\":0}},\"newText\":" +
                                     salus::editor::json_quoted(formatted) + "}]";
                        }
                    } catch (...) {
                        result = "[]";
                    }
                }
            }
            send_response(out, *id, result);
        } else if (id) {
            send_error(out, *id, -32601, "method not found");
        }
    }
    return shutdown_requested ? 0 : 0;
}

} // namespace salus::cli
