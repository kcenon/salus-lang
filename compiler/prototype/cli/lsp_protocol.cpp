#include "lsp_internal.hpp"
#include "cli_file.hpp"
#include "editor_text.hpp"
#include "format.hpp"
#include "navigation.hpp"
#include "project.hpp"
#include "replay_fingerprint.hpp"
#include "version.hpp"

#include <functional>

namespace salus::cli::lsp_detail {

bool block_shadowed_before_offset(const salus::Expr& blk, const std::string& text,
                                  const LineOffsetIndex& line_idx, const LspBraceIndex& brace_idx,
                                  std::size_t recv_offset, int target_line, std::string_view recv_text);

bool block_shadowed_before_offset(const salus::Expr& blk, const std::string& text,
                                  const LineOffsetIndex& line_idx, const LspBraceIndex& brace_idx,
                                  std::size_t recv_offset, int target_line, std::string_view recv_text);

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

std::string path_to_uri(const std::filesystem::path& path, bool canonicalize) {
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

inline bool is_lsp_ident_char(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_';
}

bool advance_lex_state(const std::string& text, std::size_t& i, LspLexState& st,
                       std::unordered_map<std::size_t, std::size_t>* brace_pairs) {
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

TaskScopeBinderState classify_enclosing_task_scope_binder(
    const salus::Program& prog, const std::string& text, std::size_t recv_offset,
    int target_line, std::string_view recv_text, bool parse_was_clean) {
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

} // namespace salus::cli::lsp_detail
