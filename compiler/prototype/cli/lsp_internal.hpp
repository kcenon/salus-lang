#pragma once

#include "cli_lsp.hpp"
#include "analysis.hpp"
#include "modules.hpp"
#include "syntax.hpp"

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

namespace salus::cli::lsp_detail {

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

struct ResolvedModuleView {
    std::string uri;
    std::string path;
    std::string text;
    std::shared_ptr<const salus::Program> program;
};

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

bool advance_lex_state(const std::string& text, std::size_t& i, LspLexState& st,
                       std::unordered_map<std::size_t, std::size_t>* brace_pairs = nullptr);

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

enum class TaskScopeBinderState { Unparsed, ConfirmedAbsent, Active, Shadowed };

struct CrossFileSymbol {
    std::string module_name;
    std::string member_name;
    std::string decl_uri;
    std::string decl_range;
    bool is_type = false;
    bool is_generic_type = false;
};

std::string json_serialize(const Json& j);
std::optional<std::string> read_lsp_message(std::istream& in);
void send_lsp_message(std::ostream& out, const std::string& payload);
void send_response(std::ostream& out, const Json& id, const std::string& result_json);
void send_error(std::ostream& out, const Json& id, int code, const std::string& message);
std::optional<std::filesystem::path> uri_to_path(std::string_view uri);
std::string path_to_uri(const std::filesystem::path& path, bool canonicalize = true);
std::string normalize_path_key(const std::filesystem::path& p);
std::string canonical_uri_key(const std::string& uri);
bool is_ident_char(char c);
bool is_reserved_or_unsupported_ident(std::string_view word);
bool is_ident_or_utf8(char c);
bool is_ascii_ws(char c);
bool preceded_by_member_sep(const std::string& masked, std::size_t abs_pos);
bool followed_by_single_colon(const std::string& masked, std::size_t abs_end);
std::string line_at(const std::string& text, std::int64_t target_line);
int utf8_byte_to_utf16(std::string_view line, std::size_t byte_offset);
std::size_t utf16_to_utf8_byte(std::string_view line, std::int64_t utf16_col);
std::size_t utf16_pos_to_offset(const std::string& text, std::int64_t line_idx, std::int64_t ch_idx);
int utf8_byte_to_codepoint_col(std::string_view line, std::size_t byte_offset, bool has_bom);
std::pair<int, int> token_span_utf16(const std::string& text, int one_based_line, int one_based_col);
TaskScopeBinderState classify_enclosing_task_scope_binder(
    const salus::Program& prog, const std::string& text, std::size_t recv_offset,
    int target_line, std::string_view recv_text, bool parse_was_clean = false);
std::vector<std::string> build_dot_shadow_variants(
    const std::string& text, std::int64_t line_idx, std::size_t dot_col, std::size_t erase_end_col);
std::string to_lower_ascii(std::string_view s);
std::string make_range_json(int start_line, int start_col, int end_line, int end_col);
std::string make_range_json(int line, int start_col, int end_col);
std::optional<std::string> ident_range_at_pos(const std::string& text, salus::Position pos,
                                                std::string_view name);
std::optional<std::tuple<int, int, int, int>> parse_range_coords(const std::string& range_json);
std::string mask_salus_comments_and_strings(std::string_view text);
std::vector<std::string_view> split_lines_view(std::string_view text);
bool pos_in_range(std::int64_t line, std::int64_t ch, const Json& range);
bool apply_content_change(std::string& text, const Json& change);
std::string build_hierarchical_symbols_json(const Json::Array& syms);
LspRange make_lsp_range(const std::string& text, const salus::Position& pos);
LspRange find_import_summary_range(const std::string& text, const std::shared_ptr<const salus::Program>& prog,
                                   const std::optional<std::filesystem::path>& root,
                                   const std::string& foreign_path);
std::string relative_display_path(const std::optional<std::filesystem::path>& root,
                                  const std::optional<std::filesystem::path>& workspace_root,
                                  const std::string& foreign_path);
std::pair<bool, std::string> normalize_for_source_digest(std::string_view raw);
std::string shift_range_json_for_bom(const Json& rng, int shift);
const std::pair<const std::string, LspSession::CachedDoc>* find_canonical_open_doc(
    const LspSession& session, const std::string& target_key,
    const std::string* pinned_uri = nullptr);
std::optional<LspSession::CachedManifest> resolve_project_for(
    LspSession& session, const std::filesystem::path& file_path);
std::shared_ptr<const salus::Program> get_parsed_program(
    LspSession& session, const std::string& uri, const std::string& text);
std::filesystem::path module_relative_file(std::string_view mod_name);
std::optional<std::filesystem::path> module_root_for(
    LspSession& session, std::string_view uri,
    const std::optional<std::filesystem::path>& fallback = std::nullopt,
    const std::string* pinned_uri = nullptr);
std::optional<std::filesystem::path> workspace_scan_root(LspSession& session, std::string_view uri);
salus::modules::Reader make_doc_reader(const LspSession& session);
bool same_document_uri(std::string_view a, std::string_view b);
std::string resolve_open_or_file_uri(const LspSession& session, const std::filesystem::path& p);
std::optional<ResolvedModuleView> resolve_imported_module(
    LspSession& session, const std::string& mod_name, const std::optional<std::filesystem::path>& root,
    bool allow_workspace_fallback = true, const std::string* pinned_uri = nullptr);
ParsedImports parse_import_info(LspSession& session, const std::string& uri, const std::string& text,
                                const std::string* pinned_uri = nullptr);
std::unordered_map<std::string, std::string> parse_import_aliases(
    LspSession& session, const std::string& uri, const std::string& text);
std::optional<std::pair<std::string, std::string>> qualified_ident_at(
    const std::string& text, std::int64_t line_idx, std::int64_t ch_idx, const std::string* masked_text = nullptr);
std::string inspect_document_json(LspSession& session, const std::string& uri, const std::string& text);
std::map<std::string, std::string> collect_workspace_files(
    const std::optional<std::filesystem::path>& workspace_root,
    const std::unordered_map<std::string, LspSession::CachedDoc>& docs,
    const std::string* pinned_uri = nullptr);
std::string build_completions(LspSession& session, const std::string& uri, const std::string& text,
                              std::int64_t line_idx, std::int64_t ch_idx);
std::map<std::string, std::string> collect_workspace_files(
    const std::optional<std::filesystem::path>& workspace_root,
    const std::unordered_map<std::string, LspSession::CachedDoc>& docs,
    const std::string* pinned_uri);

} // namespace salus::cli::lsp_detail
