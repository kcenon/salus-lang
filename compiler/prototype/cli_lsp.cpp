#include "cli_lsp.hpp"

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

    std::optional<Json> parse_value() {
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
                if (first != std::string::npos) {
                    try {
                        content_length = static_cast<std::size_t>(std::stoull(num.substr(first)));
                        got_header = true;
                    } catch (...) {
                        return std::nullopt;
                    }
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
    bool shutdown_requested = false;

    while (const auto raw = read_lsp_message(in)) {
        const auto msg = JsonParser(*raw).parse();
        if (!msg || !msg->is_object()) continue;

        const Json* id = msg->get("id");
        const std::string method = msg->get("method") ? msg->get("method")->as_string() : "";
        const Json* params = msg->get("params");

        if (method == "initialize") {
            const std::string caps =
                "{\"capabilities\":{\"textDocumentSync\":1,\"hoverProvider\":true,"
                "\"definitionProvider\":true,\"documentSymbolProvider\":true,"
                "\"documentFormattingProvider\":true},"
                "\"serverInfo\":{\"name\":\"salus-lsp\",\"version\":\"0.1.0\"}}";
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
