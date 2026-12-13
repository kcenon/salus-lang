#include "cli_lsp.hpp"
#include "cli_file.hpp"

#include "analysis.hpp"
#include "editor_text.hpp"
#include "format.hpp"
#include "modules.hpp"
#include "navigation.hpp"
#include "syntax.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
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
    bool is_int() const { return std::holds_alternative<std::int64_t>(v); }
    bool is_string() const { return std::holds_alternative<std::string>(v); }
    bool is_array() const { return std::holds_alternative<Array>(v); }
    bool is_object() const { return std::holds_alternative<Object>(v); }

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
                    if (pos_ + 4 > src_.size()) return std::nullopt;
                    unsigned code = 0;
                    for (int k = 0; k < 4; ++k) {
                        const char h = src_[pos_++];
                        code <<= 4;
                        if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(10 + h - 'a');
                        else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(10 + h - 'A');
                        else return std::nullopt;
                    }
                    if (code < 0x80) out.push_back(static_cast<char>(code));
                    else if (code < 0x800) {
                        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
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

std::optional<std::filesystem::path> uri_to_path(std::string_view uri) {
    if (!uri.starts_with("file://")) return std::nullopt;
    std::string raw(uri.substr(7));
    std::string decoded;
    decoded.reserve(raw.size());
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '%' && i + 2 < raw.size() &&
            std::isxdigit(static_cast<unsigned char>(raw[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(raw[i + 2]))) {
            const int v = std::stoi(raw.substr(i + 1, 2), nullptr, 16);
            decoded.push_back(static_cast<char>(v));
            i += 2;
        } else {
            decoded.push_back(raw[i]);
        }
    }
    return std::filesystem::path(decoded);
}

std::optional<std::filesystem::path> module_root_for(std::string_view uri) {
    if (const auto p = uri_to_path(uri); p && p->has_parent_path()) return p->parent_path();
    return std::nullopt;
}

std::string path_to_uri(const std::filesystem::path& path) {
    std::error_code ec;
    const auto abs = std::filesystem::weakly_canonical(path, ec);
    const std::string raw = ec ? path.string() : abs.string();
    std::string out = "file://";
    for (unsigned char c : raw) {
        if (c == ' ') out += "%20";
        else out.push_back(static_cast<char>(c));
    }
    return out;
}

bool is_ident_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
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

std::unordered_map<std::string, std::string> parse_import_aliases(const std::string& text) {
    std::unordered_map<std::string, std::string> aliases;
    std::istringstream iss(text);
    std::string line;
    while (std::getline(iss, line)) {
        const auto first = line.find_first_not_of(" \t\r");
        if (first == std::string::npos) continue;
        std::string_view sv(line.data() + first, line.size() - first);
        if (!sv.starts_with("import ") && !sv.starts_with("import\t")) continue;
        sv.remove_prefix(6);
        while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t')) sv.remove_prefix(1);
        const auto semi = sv.find(';');
        if (semi != std::string_view::npos) sv = sv.substr(0, semi);
        std::size_t mod_end = 0;
        while (mod_end < sv.size() && (is_ident_char(sv[mod_end]) || sv[mod_end] == '.')) ++mod_end;
        if (mod_end == 0) continue;
        const std::string mod(sv.substr(0, mod_end));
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
        aliases[alias] = mod;
    }
    return aliases;
}

std::optional<salus::modules::File> resolve_imported_module(const std::string& mod_name,
                                                            const std::optional<std::filesystem::path>& root) {
    try {
        const std::string probe_src = "module _lsp_probe;\nimport " + mod_name + ";\nfn main() -> i32 { 0 }\n";
        salus::Program probe = salus::parse(probe_src);
        std::vector<salus::modules::File> files{{"<lsp_probe>", probe_src, {}}};
        salus::modules::link(probe, root, files);
        for (std::size_t i = 1; i < files.size(); ++i) {
            if (files[i].module == mod_name) return files[i];
        }
        if (files.size() > 1) return files[1];
    } catch (...) {
        return std::nullopt;
    }
    return std::nullopt;
}

std::optional<std::pair<std::string, std::string>> qualified_ident_at(const std::string& text,
                                                                      std::int64_t line_idx,
                                                                      std::int64_t ch_idx) {
    const std::string line = line_at(text, line_idx);
    if (line.empty() || ch_idx < 0) return std::nullopt;
    std::size_t col = std::min<std::size_t>(static_cast<std::size_t>(ch_idx), line.size());
    if (col == line.size() && col > 0) --col;
    std::size_t start = col;
    while (start > 0 && (is_ident_char(line[start - 1]) || line[start - 1] == ':')) --start;
    std::size_t end = col;
    while (end < line.size() && (is_ident_char(line[end]) || line[end] == ':')) ++end;
    const std::string token = line.substr(start, end - start);
    const auto sep = token.find("::");
    if (sep == std::string::npos || sep == 0 || sep + 2 >= token.size()) return std::nullopt;
    return std::make_pair(token.substr(0, sep), token.substr(sep + 2));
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

std::string inspect_document_json(const std::string& text, const std::optional<std::filesystem::path>& root);

std::string build_completions(const std::string& uri, const std::string& text, std::int64_t line_idx,
                              std::int64_t ch_idx) {
    const std::string line = line_at(text, line_idx);
    const std::size_t col = ch_idx < 0 ? 0 : std::min<std::size_t>(static_cast<std::size_t>(ch_idx), line.size());
    std::size_t word_start = col;
    while (word_start > 0 && is_ident_char(line[word_start - 1])) --word_start;
    const std::string prefix = line.substr(word_start, col - word_start);

    std::vector<std::string> items;
    std::set<std::string> seen;
    auto push = [&](const std::string& label, int kind, const std::string& detail = {}) {
        if (!starts_with_icase(label, prefix)) return;
        if (!seen.insert(label).second) return;
        items.push_back(make_completion_item(label, kind, detail));
    };

    // Case 1: `import salus.<prefix>`
    const std::string before = line.substr(0, word_start);
    if (before.find("import") != std::string::npos && before.ends_with("salus.")) {
        static const char* kStdlibMods[] = {
            "http", "tls", "pool", "framing", "db", "obs", "pacs",
            "dicom", "hl7", "fhir", "net", "json", "text", "codec", "datetime",
        };
        for (const char* m : kStdlibMods) push(m, 9, std::string("salus.") + m);
    } else if (word_start >= 2 && line[word_start - 1] == ':' && line[word_start - 2] == ':') {
        // Case 2: `<qualifier>::<prefix>`
        std::size_t qend = word_start - 2;
        std::size_t qstart = qend;
        while (qstart > 0 && is_ident_char(line[qstart - 1])) --qstart;
        const std::string qualifier = line.substr(qstart, qend - qstart);
        if (qualifier == "io") {
            push("println", 3, "fn println(v) -> void");
            push("print", 3, "fn print(v) -> void");
            push("read_line", 3, "fn read_line() -> String");
        } else if (qualifier == "env") {
            push("get", 3, "fn get(name: str) -> Option<String>");
            push("args", 3, "fn args() -> Vec<String>");
        } else if (qualifier == "fs") {
            push("read_text", 3, "fn read_text(path: str) -> Result<String, str>");
            push("write_text", 3, "fn write_text(path: str, content: str) -> Result<void, str>");
            push("exists", 3, "fn exists(path: str) -> bool");
        } else if (qualifier == "time") {
            push("now_ms", 3, "fn now_ms() -> i64");
            push("sleep_ms", 3, "fn sleep_ms(ms: i64) -> void");
        } else if (!qualifier.empty()) {
            const auto aliases = parse_import_aliases(text);
            if (const auto it = aliases.find(qualifier); it != aliases.end()) {
                if (const auto file = resolve_imported_module(it->second, module_root_for(uri))) {
                    try {
                        const salus::Program target = salus::parse(file->text);
                        for (const auto& fn : target.functions) {
                            if (!fn.exported) continue;
                            std::string sig = "fn " + fn.name + "(";
                            for (std::size_t i = 0; i < fn.params.size(); ++i) {
                                if (i) sig += ", ";
                                sig += fn.params[i].name + ": " + fn.params[i].type.name;
                            }
                            sig += ") -> " + fn.result.name;
                            push(fn.name, 3, sig);
                        }
                        for (const auto& st : target.structures) {
                            if (!st.exported) continue;
                            push(st.name, st.variants ? 13 : 22, (st.variants ? "enum " : "struct ") + st.name);
                        }
                        for (const auto& c : target.constants) {
                            if (!c.exported) continue;
                            push(c.name, 21, "const " + c.name + ": " + c.type.name);
                        }
                    } catch (...) {
                    }
                }
            }
        }
    } else {
        // Case 3: Document symbols + keywords + primitive types
        const auto inspected = JsonParser(inspect_document_json(text, module_root_for(uri))).parse();
        if (inspected && inspected->get("symbols")) {
            for (const auto& sym : inspected->get("symbols")->as_array()) {
                const std::string name = sym.get("name") ? sym.get("name")->as_string() : "";
                if (name.empty()) continue;
                const int kind = sym.get("kind") ? static_cast<int>(sym.get("kind")->as_int(6)) : 6;
                const std::string detail = sym.get("detail") ? sym.get("detail")->as_string() : "";
                push(name, kind == 12 ? 3 : kind == 23 ? 22 : kind == 10 ? 13 : 6, detail);
            }
        }
        static const char* kKeywords[] = {
            "fn", "let", "var", "const", "struct", "enum", "export", "import", "module",
            "return", "if", "else", "while", "for", "in", "match", "async", "await",
            "pre", "post", "assert", "true", "false", "Some", "None", "Ok", "Err",
        };
        for (const char* kw : kKeywords) push(kw, 14, "keyword");
        static const char* kTypes[] = {
            "i32", "i64", "u8", "u16", "u32", "u64", "f32", "f64", "bool", "str", "String",
            "void", "Vec", "Option", "Result", "Map",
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

std::optional<std::string> resolve_cross_file_definition(const std::string& uri, const std::string& text,
                                                         std::int64_t line_idx, std::int64_t ch_idx) {
    const auto qual = qualified_ident_at(text, line_idx, ch_idx);
    if (!qual) return std::nullopt;
    const auto aliases = parse_import_aliases(text);
    const auto it = aliases.find(qual->first);
    if (it == aliases.end()) return std::nullopt;
    const auto file = resolve_imported_module(it->second, module_root_for(uri));
    if (!file || file->path.empty()) return std::nullopt;
    try {
        const salus::Program target = salus::parse(file->text);
        std::optional<salus::Position> found;
        for (const auto& fn : target.functions) {
            if (fn.name == qual->second) { found = fn.pos; break; }
        }
        if (!found) {
            for (const auto& st : target.structures) {
                if (st.name == qual->second) { found = st.pos; break; }
            }
        }
        if (!found) {
            for (const auto& c : target.constants) {
                if (c.name == qual->second) { found = c.pos; break; }
            }
        }
        if (!found) return std::nullopt;
        const int ln = std::max(0, found->line - 1);
        const int col = std::max(0, found->column - 1);
        return "{\"uri\":" + salus::editor::json_quoted(path_to_uri(file->path)) +
               ",\"range\":{\"start\":{\"line\":" + std::to_string(ln) + ",\"character\":" + std::to_string(col) +
               "},\"end\":{\"line\":" + std::to_string(ln) + ",\"character\":" +
               std::to_string(col + static_cast<int>(qual->second.size())) + "}}}";
    } catch (...) {
        return std::nullopt;
    }
}

std::string to_lower_ascii(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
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

std::string make_range_json(int line, int start_col, int end_col) {
    return "{\"start\":{\"line\":" + std::to_string(line) + ",\"character\":" + std::to_string(start_col) +
           "},\"end\":{\"line\":" + std::to_string(line) + ",\"character\":" + std::to_string(end_col) + "}}";
}

std::map<std::string, std::string> collect_workspace_files(
    const std::optional<std::filesystem::path>& workspace_root,
    const std::unordered_map<std::string, std::string>& docs) {
    std::map<std::string, std::string> files;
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
                files[path_to_uri(p)] = *text;
            }
        }
    }
    for (const auto& [u, text] : docs) {
        if (const auto p = uri_to_path(u)) {
            const std::string canon = path_to_uri(*p);
            if (canon != u) files.erase(canon);
        }
        files[u] = text;
    }
    return files;
}

std::optional<std::string> find_ident_range_on_line(const std::string& text, int one_based_line,
                                                    const std::string& name) {
    if (one_based_line < 1 || name.empty()) return std::nullopt;
    int cur_line = 1;
    std::size_t line_start = 0;
    while (cur_line < one_based_line && line_start < text.size()) {
        const auto nl = text.find('\n', line_start);
        if (nl == std::string::npos) return std::nullopt;
        line_start = nl + 1;
        ++cur_line;
    }
    const auto nl = text.find('\n', line_start);
    const std::string_view line = std::string_view(text).substr(
        line_start, nl == std::string::npos ? text.size() - line_start : nl - line_start);
    std::size_t pos = 0;
    while ((pos = line.find(name, pos)) != std::string_view::npos) {
        const bool left_ok = pos == 0 || !is_ident_char(line[pos - 1]);
        const bool right_ok = pos + name.size() == line.size() || !is_ident_char(line[pos + name.size()]);
        if (left_ok && right_ok) {
            return make_range_json(one_based_line - 1, utf8_byte_to_utf16(line, pos),
                                   utf8_byte_to_utf16(line, pos + name.size()));
        }
        pos += name.size();
    }
    return std::nullopt;
}

std::vector<std::string> find_qualified_member_ranges(const std::string& text, const std::string& alias,
                                                      const std::string& member) {
    std::vector<std::string> ranges;
    const std::string needle = alias + "::" + member;
    int line_no = 0;
    std::size_t line_start = 0;
    while (line_start <= text.size()) {
        const auto nl = text.find('\n', line_start);
        const std::string_view line = std::string_view(text).substr(
            line_start, nl == std::string::npos ? text.size() - line_start : nl - line_start);
        // Strip // comments and mask string literals on the line to avoid corrupting comments/strings.
        std::string code_line(line);
        bool in_str = false;
        for (std::size_t i = 0; i < code_line.size(); ++i) {
            if (in_str) {
                if (code_line[i] == '\\' && i + 1 < code_line.size()) {
                    code_line[i] = ' ';
                    code_line[++i] = ' ';
                    continue;
                }
                if (code_line[i] == '"') in_str = false;
                code_line[i] = ' ';
            } else if (code_line[i] == '"') {
                in_str = true;
                code_line[i] = ' ';
            } else if (code_line[i] == '/' && i + 1 < code_line.size() && code_line[i + 1] == '/') {
                code_line.resize(i);
                break;
            }
        }
        std::size_t pos = 0;
        while ((pos = code_line.find(needle, pos)) != std::string::npos) {
            const bool left_ok = pos == 0 || !is_ident_char(code_line[pos - 1]);
            const bool right_ok = pos + needle.size() == code_line.size() || !is_ident_char(code_line[pos + needle.size()]);
            if (left_ok && right_ok) {
                const std::size_t m_start_b = pos + alias.size() + 2;
                const std::size_t m_end_b = m_start_b + member.size();
                ranges.push_back(make_range_json(line_no, utf8_byte_to_utf16(line, m_start_b),
                                                 utf8_byte_to_utf16(line, m_end_b)));
            }
            pos += needle.size();
        }
        if (nl == std::string::npos) break;
        line_start = nl + 1;
        ++line_no;
    }
    return ranges;
}

std::string build_workspace_symbols(const std::string& query,
                                    const std::optional<std::filesystem::path>& workspace_root,
                                    const std::unordered_map<std::string, std::string>& docs) {
    const std::string q_lower = to_lower_ascii(query);
    const auto files = collect_workspace_files(workspace_root, docs);
    std::vector<std::string> results;
    auto push_sym = [&](const std::string& name, int kind, const std::string& uri, const std::string& text,
                        salus::Position pos) {
        if (!q_lower.empty() && to_lower_ascii(name).find(q_lower) == std::string::npos) return;
        const auto rng = find_ident_range_on_line(text, pos.line, name);
        const std::string range_json = rng ? *rng
                                           : make_range_json(std::max(0, pos.line - 1), std::max(0, pos.column - 1),
                                                             std::max(0, pos.column - 1) + static_cast<int>(name.size()));
        results.push_back("{\"name\":" + salus::editor::json_quoted(name) +
                          ",\"kind\":" + std::to_string(kind) +
                          ",\"location\":{\"uri\":" + salus::editor::json_quoted(uri) +
                          ",\"range\":" + range_json + "}}");
    };
    for (const auto& [uri, text] : files) {
        try {
            const salus::Program prog = salus::parse(text);
            for (const auto& fn : prog.functions) push_sym(fn.name, 12, uri, text, fn.pos);
            for (const auto& st : prog.structures) push_sym(st.name, st.variants ? 10 : 23, uri, text, st.pos);
            for (const auto& c : prog.constants) push_sym(c.name, 14, uri, text, c.pos);
        } catch (...) {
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

std::string build_signature_help(const std::string& uri, const std::string& text,
                                 std::int64_t line_idx, std::int64_t ch_idx) {
    std::size_t offset = 0;
    std::int64_t cur_line = 0;
    while (cur_line < line_idx && offset < text.size()) {
        if (text[offset++] == '\n') ++cur_line;
    }
    offset = std::min(text.size(), offset + static_cast<std::size_t>(std::max<std::int64_t>(0, ch_idx)));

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
        const auto aliases = parse_import_aliases(text);
        if (const auto it = aliases.find(qualifier); it != aliases.end()) {
            if (const auto file = resolve_imported_module(it->second, module_root_for(uri))) {
                try {
                    const salus::Program target = salus::parse(file->text);
                    for (const auto& fn : target.functions) {
                        if (fn.exported && fn.name == fn_name) return format_fn_sig(fn);
                    }
                } catch (...) {
                }
            }
        }
        return "null";
    }

    // Parse current doc (tolerant fallback: strip incomplete current call line if needed)
    try {
        const salus::Program prog = salus::parse(text);
        for (const auto& fn : prog.functions) {
            if (fn.name == fn_name) return format_fn_sig(fn);
        }
    } catch (...) {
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

struct CrossFileSymbol {
    std::string module_name;
    std::string member_name;
    std::string decl_uri;
    std::string decl_range;
};

std::optional<CrossFileSymbol> resolve_cross_file_symbol(
    const std::string& uri, const std::string& text, std::int64_t line_idx, std::int64_t ch_idx) {
    // Case 1: cursor on qualified `<alias>::<member>`
    if (const auto qual = qualified_ident_at(text, line_idx, ch_idx)) {
        const auto aliases = parse_import_aliases(text);
        if (const auto it = aliases.find(qual->first); it != aliases.end()) {
            if (const auto file = resolve_imported_module(it->second, module_root_for(uri)); file && !file->path.empty()) {
                try {
                    const salus::Program target = salus::parse(file->text);
                    std::optional<salus::Position> found;
                    for (const auto& fn : target.functions) if (fn.exported && fn.name == qual->second) { found = fn.pos; break; }
                    if (!found) for (const auto& st : target.structures) if (st.exported && st.name == qual->second) { found = st.pos; break; }
                    if (!found) for (const auto& c : target.constants) if (c.exported && c.name == qual->second) { found = c.pos; break; }
                    if (found) {
                        const auto rng = find_ident_range_on_line(file->text, found->line, qual->second);
                        if (rng) {
                            return CrossFileSymbol{it->second, qual->second, path_to_uri(file->path), *rng};
                        }
                    }
                } catch (...) {
                }
            }
        }
    }
    // Case 2: cursor on an exported declaration in the current file
    try {
        const salus::Program prog = salus::parse(text);
        if (prog.module_name.empty()) return std::nullopt;
        const int target_line = static_cast<int>(line_idx) + 1;
        auto match_decl = [&](const std::string& name, salus::Position pos) -> std::optional<CrossFileSymbol> {
            if (pos.line != target_line) return std::nullopt;
            const auto rng = find_ident_range_on_line(text, pos.line, name);
            if (!rng) return std::nullopt;
            // Require cursor column to actually fall within the declaration identifier, not a parameter on the same line.
            const auto parsed_rng = JsonParser(*rng).parse();
            if (!parsed_rng || !pos_in_range(line_idx, ch_idx, *parsed_rng)) return std::nullopt;
            return CrossFileSymbol{prog.module_name, name, uri, *rng};
        };
        for (const auto& fn : prog.functions) {
            if (fn.exported) if (auto r = match_decl(fn.name, fn.pos)) return r;
        }
        for (const auto& st : prog.structures) {
            if (st.exported) if (auto r = match_decl(st.name, st.pos)) return r;
        }
        for (const auto& c : prog.constants) {
            if (c.exported) if (auto r = match_decl(c.name, c.pos)) return r;
        }
    } catch (...) {
    }
    return std::nullopt;
}

std::string inspect_document_json(const std::string& text, const std::optional<std::filesystem::path>& root) {
    std::ostringstream os;
    try {
        salus::navigation::inspect(text, os, root);
    } catch (...) {
        return "{\"symbols\":[],\"occurrences\":[]}";
    }
    return os.str();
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

void publish_diagnostics(std::ostream& out, const std::string& uri, const std::string& text) {
    std::vector<salus::Diagnostic> diags;
    const auto root = module_root_for(uri);
    const std::string label = uri_to_path(uri) ? uri_to_path(uri)->string() : uri;
    try {
        salus::Program program = salus::parse(text);
        std::vector<salus::modules::File> files{{label, text, {}}};
        salus::modules::link(program, root, files);
        salus::detail::collect_diagnostics(program, false, 32, diags, false);
    } catch (const salus::Diagnostic& d) {
        diags.push_back(d);
    } catch (...) {
        // Keep LSP resilient on unexpected internal errors.
    }

    std::ostringstream payload;
    payload << "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":"
            << salus::editor::json_quoted(uri) << ",\"diagnostics\":[";
    bool first = true;
    for (const auto& d : diags) {
        if (d.pos.file != 0) continue;
        if (!first) payload << ',';
        first = false;
        const int line = std::max(0, d.pos.line - 1);
        const int col = std::max(0, d.pos.column - 1);
        payload << "{\"range\":{\"start\":{\"line\":" << line << ",\"character\":" << col
                << "},\"end\":{\"line\":" << line << ",\"character\":" << (col + 1)
                << "}},\"severity\":1,\"code\":" << salus::editor::json_quoted(d.code)
                << ",\"source\":\"salus\",\"message\":" << salus::editor::json_quoted(d.message) << "}";
    }
    payload << "]}}";
    send_lsp_message(out, payload.str());
}

} // namespace

int run_lsp(std::istream& in, std::ostream& out) {
    std::unordered_map<std::string, std::string> docs;
    std::optional<std::filesystem::path> workspace_root;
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
                    workspace_root = uri_to_path(params->get("rootUri")->as_string());
                } else if (params->get("rootPath") && params->get("rootPath")->is_string()) {
                    workspace_root = std::filesystem::path(params->get("rootPath")->as_string());
                }
            }
            const std::string caps =
                "{\"capabilities\":{\"textDocumentSync\":1,\"hoverProvider\":true,"
                "\"definitionProvider\":true,\"referencesProvider\":true,"
                "\"renameProvider\":{\"prepareProvider\":true},\"codeActionProvider\":true,"
                "\"documentSymbolProvider\":true,\"workspaceSymbolProvider\":true,"
                "\"documentFormattingProvider\":true,"
                "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
                "\"completionProvider\":{\"triggerCharacters\":[\".\",\":\"]}},"
                "\"serverInfo\":{\"name\":\"salus-lsp\",\"version\":\"0.4.0\"}}";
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
                    docs[uri] = text;
                    publish_diagnostics(out, uri, text);
                }
            }
        } else if (method == "textDocument/didChange" && params) {
            const auto* td = params->get("textDocument");
            const auto* changes = params->get("contentChanges");
            if (td && changes && changes->is_array() && !changes->as_array().empty()) {
                const std::string uri = td->get("uri") ? td->get("uri")->as_string() : "";
                const auto& last = changes->as_array().back();
                if (!uri.empty() && last.get("text")) {
                    docs[uri] = last.get("text")->as_string();
                    publish_diagnostics(out, uri, docs[uri]);
                }
            }
        } else if (method == "textDocument/didClose" && params) {
            if (const auto* td = params->get("textDocument")) {
                const std::string uri = td->get("uri") ? td->get("uri")->as_string() : "";
                docs.erase(uri);
                if (!uri.empty()) {
                    send_lsp_message(out, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                                          "\"params\":{\"uri\":" + salus::editor::json_quoted(uri) +
                                          ",\"diagnostics\":[]}}");
                }
            }
        } else if (method == "textDocument/documentSymbol" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = docs.find(uri); it != docs.end()) {
                    const auto inspected = JsonParser(inspect_document_json(it->second, module_root_for(uri))).parse();
                    if (inspected && inspected->get("symbols")) result = json_serialize(*inspected->get("symbols"));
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
                if (const auto it = docs.find(uri); it != docs.end()) {
                    const auto inspected = JsonParser(inspect_document_json(it->second, module_root_for(uri))).parse();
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
                                }
                            } else {
                                if (occ.get("symbol") && occ.get("symbol")->is_int()) {
                                    const auto idx = static_cast<std::size_t>(occ.get("symbol")->as_int());
                                    if (idx < syms.size() && syms[idx].get("selectionRange")) {
                                        result = "{\"uri\":" + salus::editor::json_quoted(uri) +
                                                 ",\"range\":" + json_serialize(*syms[idx].get("selectionRange")) + "}";
                                    }
                                }
                            }
                            break;
                        }
                    }
                    if (method == "textDocument/definition" && result == "null") {
                        if (const auto cross = resolve_cross_file_definition(uri, it->second, line, ch)) {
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
                if (const auto it = docs.find(uri); it != docs.end()) {
                    result = build_completions(uri, it->second, line, ch);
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
                if (const auto it = docs.find(uri); it != docs.end()) {
                    std::vector<std::string> locs;
                    std::set<std::string> seen_locs;
                    auto add_loc = [&](const std::string& loc_uri, const std::string& range_json) {
                        if (range_json.empty()) return;
                        const std::string key = loc_uri + "|" + range_json;
                        if (seen_locs.insert(key).second) {
                            locs.push_back("{\"uri\":" + salus::editor::json_quoted(loc_uri) +
                                           ",\"range\":" + range_json + "}");
                        }
                    };
                    const auto inspected = JsonParser(inspect_document_json(it->second, module_root_for(uri))).parse();
                    if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                        const auto& occs = inspected->get("occurrences")->as_array();
                        const auto& syms = inspected->get("symbols")->as_array();
                        std::optional<std::int64_t> target_sym;
                        for (const auto& occ : occs) {
                            const auto* rng = occ.get("range");
                            if (!rng || !pos_in_range(line, ch, *rng)) continue;
                            if (occ.get("symbol") && occ.get("symbol")->is_int()) {
                                target_sym = occ.get("symbol")->as_int();
                                break;
                            }
                        }
                        if (target_sym) {
                            const std::string decl_range =
                                (*target_sym >= 0 && static_cast<std::size_t>(*target_sym) < syms.size() &&
                                 syms[static_cast<std::size_t>(*target_sym)].get("selectionRange"))
                                    ? json_serialize(*syms[static_cast<std::size_t>(*target_sym)].get("selectionRange"))
                                    : std::string{};
                            if (include_decl) add_loc(uri, decl_range);
                            for (const auto& occ : occs) {
                                if (!occ.get("symbol") || !occ.get("symbol")->is_int() ||
                                    occ.get("symbol")->as_int() != *target_sym)
                                    continue;
                                const auto* rng = occ.get("range");
                                if (!rng) continue;
                                const std::string rs = json_serialize(*rng);
                                if (!include_decl && rs == decl_range) continue;
                                add_loc(uri, rs);
                            }
                        }
                    }
                    if (const auto xsym = resolve_cross_file_symbol(uri, it->second, line, ch)) {
                        if (include_decl) add_loc(xsym->decl_uri, xsym->decl_range);
                        const auto root = workspace_root ? workspace_root : module_root_for(uri);
                        for (const auto& [f_uri, f_text] : collect_workspace_files(root, docs)) {
                            const auto aliases = parse_import_aliases(f_text);
                            for (const auto& [alias, mod] : aliases) {
                                if (mod != xsym->module_name) continue;
                                for (const auto& r : find_qualified_member_ranges(f_text, alias, xsym->member_name)) {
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
                if (const auto it = docs.find(uri); it != docs.end()) {
                    const auto inspected = JsonParser(inspect_document_json(it->second, module_root_for(uri))).parse();
                    if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                        const auto& syms = inspected->get("symbols")->as_array();
                        for (const auto& occ : inspected->get("occurrences")->as_array()) {
                            const auto* rng = occ.get("range");
                            if (!rng || !pos_in_range(line, ch, *rng)) continue;
                            if (occ.get("symbol") && occ.get("symbol")->is_int()) {
                                const auto idx = static_cast<std::size_t>(occ.get("symbol")->as_int());
                                if (idx < syms.size() && syms[idx].get("name")) {
                                    result = "{\"range\":" + json_serialize(*rng) +
                                             ",\"placeholder\":" + salus::editor::json_quoted(syms[idx].get("name")->as_string()) + "}";
                                }
                            }
                            break;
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
                                         std::all_of(new_name.begin(), new_name.end(), is_ident_char);
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                if (valid_ident) {
                    if (const auto it = docs.find(uri); it != docs.end()) {
                        std::map<std::string, std::vector<std::string>> edits_by_uri;
                        std::set<std::string> seen;
                        auto push_edit = [&](const std::string& edit_uri, const std::string& range_json) {
                            if (range_json.empty()) return;
                            const std::string key = edit_uri + "|" + range_json;
                            if (seen.insert(key).second) {
                                edits_by_uri[edit_uri].push_back(
                                    "{\"range\":" + range_json + ",\"newText\":" +
                                    salus::editor::json_quoted(new_name) + "}");
                            }
                        };
                        const auto inspected = JsonParser(inspect_document_json(it->second, module_root_for(uri))).parse();
                        if (inspected && inspected->get("occurrences") && inspected->get("symbols")) {
                            const auto& occs = inspected->get("occurrences")->as_array();
                            const auto& syms = inspected->get("symbols")->as_array();
                            std::optional<std::int64_t> target_sym;
                            for (const auto& occ : occs) {
                                const auto* rng = occ.get("range");
                                if (!rng || !pos_in_range(line, ch, *rng)) continue;
                                if (occ.get("symbol") && occ.get("symbol")->is_int()) {
                                    target_sym = occ.get("symbol")->as_int();
                                    break;
                                }
                            }
                            if (target_sym) {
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
                        }
                        if (const auto xsym = resolve_cross_file_symbol(uri, it->second, line, ch)) {
                            push_edit(xsym->decl_uri, xsym->decl_range);
                            const auto root = workspace_root ? workspace_root : module_root_for(uri);
                            for (const auto& [f_uri, f_text] : collect_workspace_files(root, docs)) {
                                const auto aliases = parse_import_aliases(f_text);
                                for (const auto& [alias, mod] : aliases) {
                                    if (mod != xsym->module_name) continue;
                                    for (const auto& r : find_qualified_member_ranges(f_text, alias, xsym->member_name)) {
                                        push_edit(f_uri, r);
                                    }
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
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/codeAction" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = docs.find(uri); it != docs.end()) {
                    std::vector<std::string> actions;
                    bool missing_module = false;
                    if (const auto* ctx = params->get("context"); ctx && ctx->get("diagnostics") && ctx->get("diagnostics")->is_array()) {
                        for (const auto& d : ctx->get("diagnostics")->as_array()) {
                            const std::string code = d.get("code") ? d.get("code")->as_string() : "";
                            const std::string msg = d.get("message") ? d.get("message")->as_string() : "";
                            if (code == "E_SYNTAX" && msg.find("module") != std::string::npos) {
                                missing_module = true;
                                break;
                            }
                        }
                    }
                    if (missing_module) {
                        actions.push_back(
                            "{\"title\":\"Add module declaration\",\"kind\":\"quickfix\",\"isPreferred\":true,"
                            "\"edit\":{\"changes\":{" + salus::editor::json_quoted(uri) +
                            ":[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,\"character\":0}},"
                            "\"newText\":\"module app;\\n\"}]}}}");
                    }
                    try {
                        const std::string formatted = salus::formatting::format(it->second, "    ");
                        if (formatted != it->second) {
                            const std::size_t line_count =
                                static_cast<std::size_t>(std::count(it->second.begin(), it->second.end(), '\n')) + 1;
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
            send_response(out, *id, build_workspace_symbols(query, workspace_root, docs));
        } else if (method == "textDocument/signatureHelp" && id) {
            std::string result = "null";
            if (params && params->get("textDocument") && params->get("position")) {
                const std::string uri = params->get("textDocument")->get("uri")
                                            ? params->get("textDocument")->get("uri")->as_string()
                                            : "";
                const auto* pos = params->get("position");
                const auto line = pos->get("line") ? pos->get("line")->as_int() : 0;
                const auto ch = pos->get("character") ? pos->get("character")->as_int() : 0;
                if (const auto it = docs.find(uri); it != docs.end()) {
                    result = build_signature_help(uri, it->second, line, ch);
                }
            }
            send_response(out, *id, result);
        } else if (method == "textDocument/formatting" && id) {
            std::string result = "[]";
            if (params && params->get("textDocument") && params->get("textDocument")->get("uri")) {
                const std::string uri = params->get("textDocument")->get("uri")->as_string();
                if (const auto it = docs.find(uri); it != docs.end()) {
                    try {
                        const std::string formatted =
                            salus::formatting::format(it->second, "    ");
                        const std::size_t line_count =
                            static_cast<std::size_t>(std::count(it->second.begin(), it->second.end(), '\n')) + 1;
                        result = "[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":" +
                                 std::to_string(line_count) + ",\"character\":0}},\"newText\":" +
                                 salus::editor::json_quoted(formatted) + "}]";
                    } catch (...) {
                        result = "[]";
                    }
                }
            }
            send_response(out, *id, result);
        } else if (id) {
            send_response(out, *id, "null");
        }
    }
    return shutdown_requested ? 0 : 0;
}

} // namespace salus::cli
