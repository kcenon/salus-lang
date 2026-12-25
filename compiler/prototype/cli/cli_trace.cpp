#include "cli_trace.hpp"
#include "cli_file.hpp"
#include "modules.hpp"
#include "project.hpp"
#include "trace_site.hpp"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace salus::cli {
namespace {
using editor::json_quoted;

struct JsonValue {
    enum class Kind { Null, Bool, Int, Float, String, Array, Object };
    Kind kind = Kind::Null;
    bool boolean = false;
    std::int64_t integer = 0;
    std::string str;
    std::vector<JsonValue> arr;
    std::map<std::string, JsonValue> obj;
    Position pos{};
};

class JsonParser {
public:
    explicit JsonParser(std::string_view src) : src_(src) {}

    bool parse(JsonValue& out) {
        skip_ws();
        if (!parse_value(out, 0)) {
            if (error_message_.empty()) fail_here("invalid JSON in evidence report");
            return false;
        }
        skip_ws();
        if (pos_ != src_.size()) {
            fail_here("unexpected trailing tokens in evidence JSON");
            return false;
        }
        return true;
    }

    Position error_pos() const { return error_pos_; }
    const std::string& error_message() const { return error_message_; }

private:
    static constexpr int kMaxDepth = 16;

    Position cur_pos() const { return {line_, col_, 0}; }

    void advance_char() {
        const unsigned char c = static_cast<unsigned char>(src_[pos_++]);
        if (c == '\n') {
            ++line_;
            col_ = 1;
        } else if ((c & 0xC0u) != 0x80u) {
            ++col_;
        }
    }

    bool fail_at(Position p, std::string msg) {
        if (error_message_.empty()) {
            error_pos_ = p;
            error_message_ = std::move(msg);
        }
        return false;
    }

    bool fail_here(std::string msg) { return fail_at(cur_pos(), std::move(msg)); }

    void skip_ws() {
        while (pos_ < src_.size()) {
            const char c = src_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') advance_char();
            else break;
        }
    }

    bool parse_value(JsonValue& out, int depth) {
        if (depth > kMaxDepth) return fail_here("evidence JSON nesting limit exceeded");
        if (pos_ >= src_.size()) return fail_here("unexpected end of evidence JSON");
        out.pos = cur_pos();
        const char c = src_[pos_];
        if (c == '{') return parse_object(out, depth + 1);
        if (c == '[') return parse_array(out, depth + 1);
        if (c == '"') {
            out.kind = JsonValue::Kind::String;
            return parse_string(out.str);
        }
        if (c == 't' && src_.substr(pos_).starts_with("true")) {
            for (int k = 0; k < 4; ++k) advance_char();
            out.kind = JsonValue::Kind::Bool;
            out.boolean = true;
            return true;
        }
        if (c == 'f' && src_.substr(pos_).starts_with("false")) {
            for (int k = 0; k < 5; ++k) advance_char();
            out.kind = JsonValue::Kind::Bool;
            out.boolean = false;
            return true;
        }
        if (c == 'n' && src_.substr(pos_).starts_with("null")) {
            for (int k = 0; k < 4; ++k) advance_char();
            out.kind = JsonValue::Kind::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parse_number(out);
        return fail_here("invalid JSON token in evidence report");
    }

    bool parse_string(std::string& out) {
        const Position start = cur_pos();
        if (pos_ >= src_.size() || src_[pos_] != '"') return fail_at(start, "expected JSON string");
        advance_char();
        out.clear();
        while (pos_ < src_.size()) {
            const unsigned char ch = static_cast<unsigned char>(src_[pos_]);
            if (ch == '"') {
                advance_char();
                return true;
            }
            if (ch < 0x20u) return fail_here("control character in JSON string");
            if (ch != '\\') {
                out.push_back(static_cast<char>(ch));
                advance_char();
                continue;
            }
            advance_char(); // '\\'
            if (pos_ >= src_.size()) return fail_here("unterminated escape in JSON string");
            const char esc = src_[pos_];
            advance_char();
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
                auto parse_hex4 = [&](std::uint32_t& code_unit) -> bool {
                    if (pos_ + 4 > src_.size()) return false;
                    code_unit = 0;
                    for (int k = 0; k < 4; ++k) {
                        const char h = src_[pos_];
                        code_unit <<= 4;
                        if (h >= '0' && h <= '9') code_unit |= static_cast<std::uint32_t>(h - '0');
                        else if (h >= 'a' && h <= 'f') code_unit |= static_cast<std::uint32_t>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') code_unit |= static_cast<std::uint32_t>(h - 'A' + 10);
                        else return false;
                        advance_char();
                    }
                    return true;
                };
                std::uint32_t cp = 0;
                if (!parse_hex4(cp)) return fail_here("invalid \\uXXXX escape in JSON string");
                if (cp == 0u) return fail_here("embedded NUL in JSON string");
                if (cp >= 0xDC00u && cp <= 0xDFFFu) return fail_here("unpaired UTF-16 low surrogate in JSON string");
                if (cp >= 0xD800u && cp <= 0xDBFFu) {
                    if (pos_ + 6 > src_.size() || src_[pos_] != '\\' || src_[pos_ + 1] != 'u')
                        return fail_here("missing UTF-16 low surrogate in JSON string");
                    advance_char();
                    advance_char();
                    std::uint32_t lo = 0;
                    if (!parse_hex4(lo) || lo < 0xDC00u || lo > 0xDFFFu)
                        return fail_here("invalid UTF-16 low surrogate in JSON string");
                    cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                }
                if (cp < 0x80u) {
                    out.push_back(static_cast<char>(cp));
                } else if (cp < 0x800u) {
                    out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                } else if (cp < 0x10000u) {
                    out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                } else {
                    out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
                    out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
                    out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                    out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                }
                break;
            }
            default: return fail_here("unsupported escape sequence in JSON string");
            }
        }
        return fail_at(start, "unterminated JSON string");
    }

    bool parse_number(JsonValue& out) {
        const std::size_t start = pos_;
        if (src_[pos_] == '-') advance_char();
        if (pos_ >= src_.size()) return fail_here("invalid JSON number");
        if (src_[pos_] == '0') {
            advance_char();
        } else if (src_[pos_] >= '1' && src_[pos_] <= '9') {
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') advance_char();
        } else {
            return fail_here("invalid JSON number");
        }
        bool is_float = false;
        if (pos_ < src_.size() && src_[pos_] == '.') {
            is_float = true;
            advance_char();
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return fail_here("invalid JSON fraction");
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') advance_char();
        }
        if (pos_ < src_.size() && (src_[pos_] == 'e' || src_[pos_] == 'E')) {
            is_float = true;
            advance_char();
            if (pos_ < src_.size() && (src_[pos_] == '+' || src_[pos_] == '-')) advance_char();
            if (pos_ >= src_.size() || src_[pos_] < '0' || src_[pos_] > '9') return fail_here("invalid JSON exponent");
            while (pos_ < src_.size() && src_[pos_] >= '0' && src_[pos_] <= '9') advance_char();
        }
        const std::string_view token = src_.substr(start, pos_ - start);
        if (is_float) {
            out.kind = JsonValue::Kind::Float;
            out.str = std::string(token);
            return true;
        }
        std::int64_t val = 0;
        const auto [end, ec] = std::from_chars(token.data(), token.data() + token.size(), val);
        if (ec == std::errc::result_out_of_range && end == token.data() + token.size()) {
            out.kind = JsonValue::Kind::Float;
            out.str = std::string(token);
            return true;
        }
        if (ec != std::errc{} || end != token.data() + token.size()) return fail_here("invalid JSON integer");
        out.kind = JsonValue::Kind::Int;
        out.integer = val;
        return true;
    }

    bool parse_array(JsonValue& out, int depth) {
        const Position open = cur_pos();
        advance_char(); // '['
        out.kind = JsonValue::Kind::Array;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == ']') {
            advance_char();
            return true;
        }
        for (;;) {
            JsonValue elem;
            if (!parse_value(elem, depth)) return false;
            out.arr.push_back(std::move(elem));
            skip_ws();
            if (pos_ >= src_.size()) return fail_at(open, "unclosed JSON array");
            if (src_[pos_] == ']') {
                advance_char();
                return true;
            }
            if (src_[pos_] != ',') return fail_here("expected ',' or ']' in JSON array");
            advance_char();
            skip_ws();
        }
    }

    bool parse_object(JsonValue& out, int depth) {
        const Position open = cur_pos();
        advance_char(); // '{'
        out.kind = JsonValue::Kind::Object;
        skip_ws();
        if (pos_ < src_.size() && src_[pos_] == '}') {
            advance_char();
            return true;
        }
        for (;;) {
            const Position key_pos = cur_pos();
            std::string key;
            if (!parse_string(key)) return false;
            skip_ws();
            if (pos_ >= src_.size() || src_[pos_] != ':') return fail_here("expected ':' after JSON object key");
            advance_char();
            skip_ws();
            JsonValue val;
            if (!parse_value(val, depth)) return false;
            if (!out.obj.emplace(std::move(key), std::move(val)).second)
                return fail_at(key_pos, "duplicate key in evidence JSON");
            skip_ws();
            if (pos_ >= src_.size()) return fail_at(open, "unclosed JSON object");
            if (src_[pos_] == '}') {
                advance_char();
                return true;
            }
            if (src_[pos_] != ',') return fail_here("expected ',' or '}' in JSON object");
            advance_char();
            skip_ws();
        }
    }

    std::string_view src_;
    std::size_t pos_ = 0;
    int line_ = 1;
    int col_ = 1;
    Position error_pos_{1, 1, 0};
    std::string error_message_;
};

const JsonValue* find_key(const JsonValue& obj, std::string_view key) {
    if (obj.kind != JsonValue::Kind::Object) return nullptr;
    const auto it = obj.obj.find(std::string(key));
    return it == obj.obj.end() ? nullptr : &it->second;
}

std::string_view trim_ascii(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) return {};
    const auto last = s.find_last_not_of(" \t\r");
    return s.substr(first, last - first + 1);
}

struct Implementation {
    Site site;
    std::string kind, hazard;
};
struct EvidenceResult {
    Site site;
    std::string suite, target, test_id, function, status;
    std::vector<std::string> verifies;
};
struct Row {
    std::optional<Site> required; // 제공된 목록에서 처음 나타나는 항목이다.
    std::vector<Implementation> implementations;
    std::vector<Site> tests;
    bool external = false;
    std::optional<std::string> explicit_kind;
    std::set<std::string> groups;
    std::optional<std::string> parent;
    std::vector<EvidenceResult> evidence;

    std::string_view kind() const {
        if (required) return "requirement";
        if (implementations.empty()) return "unresolved";
        return implementations.front().kind;
    }
    std::string_view hazard() const {
        if (kind() == "risk_control") return implementations.front().hazard;
        return {};
    }
};
struct Issue {
    Site site;
    std::string code, message, id;
};

struct Index {
    std::map<std::string, Row> rows;
    std::vector<Issue> issues;
    std::map<std::string, Site> seen_test_ids;
    std::vector<EvidenceResult> evidence_records;
    bool has_evidence_inputs = false;
    bool all_inputs = true;
    int status = 0;

    void issue(Site site, std::string code, std::string message, std::string id = {}) {
        issues.push_back({std::move(site), std::move(code), std::move(message), std::move(id)});
        status = std::max(status, 1);
    }

    // 가져온 모듈까지 검사하지만 연결 표지는 이 소스의 함수에서만 모은다. 모듈이 검사 범위 안에 있으면
    // 그 파일을 읽을 때 따로 모이므로, 범위 밖의 모듈이 결과에 섞이거나 두 번 세어지지 않는다.
    void collect(const std::string& path, const std::optional<std::string>& root, std::vector<modules::File>& files) {
        auto source = read_file(path);
        if (!source) throw std::runtime_error("cannot read the Salus source file");
        const Program program = modules::load(path, std::move(*source), root, files);
        check(program, false);
        for (const auto& fn : program.functions) {
            if (fn.pos.file != 0) break; // 시작 소스의 함수가 먼저 온다.
            const Site site{path, fn.name, fn.pos, fn.trace.test_id};
            if (fn.is_test && fn.trace.test_id) {
                const Site plain_site{path, fn.name, fn.pos, {}};
                if (seen_test_ids.contains(*fn.trace.test_id)) {
                    issue(plain_site, "E_TRACE_DUPLICATE_TEST_ID", "duplicate test ID: " + *fn.trace.test_id,
                          *fn.trace.test_id);
                } else {
                    seen_test_ids.emplace(*fn.trace.test_id, plain_site);
                }
            }
            for (const auto& id : fn.trace.requirements)
                rows[id].implementations.push_back({site, "requirement", {}});
            for (const auto& [id, hazard] : fn.trace.controls)
                rows[id].implementations.push_back({site, "risk_control", hazard});
            for (const auto& id : fn.trace.verifies) rows[id].tests.push_back(site);
            if (fn.exported && !fn.is_test && !fn.is_test_only && fn.trace.requirements.empty())
                issue(Site{path, fn.name, fn.pos, {}}, "E_TRACE_PUBLIC", "exported function has no #[req]: " + fn.name);
        }
    }

    void inventory(const std::string& path) {
        auto data = read_file(path);
        if (!data) throw std::runtime_error("cannot read the requirements inventory");
        if (data->starts_with("\xEF\xBB\xBF")) data->erase(0, 3);
        std::istringstream in(std::move(*data));
        int line = 0;
        for (std::string raw; std::getline(in, raw);) {
            ++line;
            const auto first = raw.find_first_not_of(" \t\r");
            if (first == raw.npos) continue;
            const auto last = raw.find_last_not_of(" \t\r");
            const std::string_view trimmed = std::string_view(raw).substr(first, last - first + 1);
            if (trimmed.front() == '#') continue; // '#'로 시작하는 줄은 주석 또는 그룹 머리말이다.
            const auto hash = trimmed.find('#');
            const std::string_view id_view = trim_ascii(hash == std::string_view::npos ? trimmed : trimmed.substr(0, hash));
            const std::string id(id_view);
            const Site origin{path, {}, {line, static_cast<int>(first + 1), 0}, {}};
            if (!valid_trace_id(id)) {
                all_inputs = false;
                issue(origin, "E_TRACE_INVENTORY", "expected one trace ID per nonblank line");
                continue;
            }
            Row& row = rows[id];
            if (!row.required) row.required = origin;
            if (hash == std::string_view::npos) continue;

            const std::string_view meta = trim_ascii(trimmed.substr(hash + 1));
            std::size_t pos = 0;
            while (pos < meta.size()) {
                while (pos < meta.size() && (meta[pos] == ' ' || meta[pos] == '\t')) ++pos;
                if (pos >= meta.size()) break;
                const auto sep = meta.find_first_of(" \t", pos);
                const std::string_view tok = sep == std::string_view::npos ? meta.substr(pos) : meta.substr(pos, sep - pos);
                pos = sep == std::string_view::npos ? meta.size() : sep;
                const auto eq = tok.find('=');
                if (eq == std::string_view::npos) continue;
                const std::string_view key = tok.substr(0, eq);
                const std::string_view val = tok.substr(eq + 1);
                if (key == "group") {
                    if (val.empty()) {
                        all_inputs = false;
                        issue(origin, "E_TRACE_INVENTORY", "invalid group metadata in requirements inventory", id);
                        continue;
                    }
                    std::size_t gpos = 0;
                    bool ok = true;
                    while (gpos <= val.size()) {
                        const auto comma = val.find(',', gpos);
                        const std::string_view g =
                            comma == std::string_view::npos ? val.substr(gpos) : val.substr(gpos, comma - gpos);
                        if (g.empty() || !valid_trace_id(g)) {
                            ok = false;
                            break;
                        }
                        row.groups.emplace(g);
                        if (comma == std::string_view::npos) break;
                        gpos = comma + 1;
                    }
                    if (!ok) {
                        all_inputs = false;
                        issue(origin, "E_TRACE_INVENTORY", "invalid group metadata in requirements inventory", id);
                    }
                } else if (key == "parent") {
                    if (!valid_trace_id(val)) {
                        all_inputs = false;
                        issue(origin, "E_TRACE_INVENTORY", "invalid parent metadata in requirements inventory", id);
                    } else if (row.parent && *row.parent != val) {
                        issue(origin, "E_TRACE_CONFLICT",
                              id + " expects parent " + *row.parent + ", found " + std::string(val), id);
                    } else {
                        row.parent = std::string(val);
                    }
                } else if (key == "kind") {
                    if (val != "requirement" && val != "external") {
                        all_inputs = false;
                        issue(origin, "E_TRACE_INVENTORY", "invalid kind metadata in requirements inventory", id);
                    } else if (row.explicit_kind && *row.explicit_kind != val) {
                        issue(origin, "E_TRACE_CONFLICT",
                              id + " expects kind " + *row.explicit_kind + ", found " + std::string(val), id);
                    } else {
                        row.explicit_kind = std::string(val);
                        if (val == "external") row.external = true;
                    }
                }
            }
        }
    }

    void add_evidence(const std::string& path) {
        has_evidence_inputs = true;
        auto data = read_file(path);
        if (!data) throw std::runtime_error("cannot read the evidence report");
        if (data->starts_with("\xEF\xBB\xBF")) data->erase(0, 3);
        JsonValue root;
        JsonParser parser(*data);
        if (!parser.parse(root)) {
            all_inputs = false;
            issue(Site{path, {}, parser.error_pos(), {}}, "E_TRACE_EVIDENCE", parser.error_message());
            return;
        }
        if (root.kind != JsonValue::Kind::Object) {
            all_inputs = false;
            issue(Site{path, {}, root.pos, {}}, "E_TRACE_EVIDENCE", "expected JSON object in evidence report");
            return;
        }
        const JsonValue* version = find_key(root, "salusEvidence");
        if (!version || version->kind != JsonValue::Kind::Int || version->integer != 1) {
            all_inputs = false;
            issue(Site{path, {}, version ? version->pos : root.pos, {}}, "E_TRACE_EVIDENCE",
                  "expected salusEvidence: 1");
            return;
        }
        std::string suite = path;
        if (const JsonValue* s = find_key(root, "suite")) {
            if (s->kind != JsonValue::Kind::String) {
                all_inputs = false;
                issue(Site{path, {}, s->pos, {}}, "E_TRACE_EVIDENCE", "expected suite string in evidence report");
                return;
            }
            suite = s->str;
        }
        std::string target;
        if (const JsonValue* t = find_key(root, "target")) {
            if (t->kind != JsonValue::Kind::String) {
                all_inputs = false;
                issue(Site{path, {}, t->pos, {}}, "E_TRACE_EVIDENCE", "expected target string in evidence report");
                return;
            }
            target = t->str;
        }
        const JsonValue* results = find_key(root, "results");
        if (!results || results->kind != JsonValue::Kind::Array) {
            all_inputs = false;
            issue(Site{path, {}, results ? results->pos : root.pos, {}}, "E_TRACE_EVIDENCE",
                  "expected results array in evidence report");
            return;
        }
        for (const JsonValue& entry : results->arr) {
            Site entry_site{path, {}, entry.pos, {}};
            if (entry.kind != JsonValue::Kind::Object) {
                all_inputs = false;
                issue(entry_site, "E_TRACE_EVIDENCE", "expected object entry in results");
                continue;
            }
            const JsonValue* tid = find_key(entry, "test_id");
            if (!tid || tid->kind != JsonValue::Kind::String || !valid_trace_id(tid->str)) {
                all_inputs = false;
                issue(Site{path, {}, tid ? tid->pos : entry.pos, {}}, "E_TRACE_EVIDENCE",
                      "expected valid test_id in evidence entry");
                continue;
            }
            std::string func = tid->str;
            if (const JsonValue* fn = find_key(entry, "function")) {
                if (fn->kind != JsonValue::Kind::String) {
                    all_inputs = false;
                    issue(Site{path, {}, fn->pos, {}}, "E_TRACE_EVIDENCE", "expected function string in evidence entry");
                    continue;
                }
                if (!fn->str.empty()) func = fn->str;
            }
            entry_site.name = func;
            const JsonValue* st = find_key(entry, "status");
            if (!st || st->kind != JsonValue::Kind::String ||
                (st->str != "passed" && st->str != "failed" && st->str != "skipped" && st->str != "error")) {
                all_inputs = false;
                issue(Site{path, func, st ? st->pos : entry.pos, {}}, "E_TRACE_EVIDENCE",
                      "expected status passed, failed, skipped or error in evidence entry");
                continue;
            }
            const JsonValue* ver = find_key(entry, "verifies");
            if (!ver || ver->kind != JsonValue::Kind::Array || ver->arr.empty()) {
                all_inputs = false;
                issue(Site{path, func, ver ? ver->pos : entry.pos, {}}, "E_TRACE_EVIDENCE",
                      "expected non-empty verifies array of trace IDs in evidence entry");
                continue;
            }
            std::vector<std::string> verifies;
            verifies.reserve(ver->arr.size());
            bool bad_ver = false;
            for (const JsonValue& item : ver->arr) {
                if (item.kind != JsonValue::Kind::String || !valid_trace_id(item.str)) {
                    all_inputs = false;
                    issue(Site{path, func, item.pos, {}}, "E_TRACE_EVIDENCE",
                          "expected trace ID string in verifies array");
                    bad_ver = true;
                    break;
                }
                verifies.push_back(item.str);
            }
            if (bad_ver) continue;

            if (seen_test_ids.contains(tid->str)) {
                issue(entry_site, "E_TRACE_DUPLICATE_TEST_ID", "duplicate test ID: " + tid->str, tid->str);
            } else {
                seen_test_ids.emplace(tid->str, entry_site);
            }
            evidence_records.push_back({entry_site, suite, target, tid->str, func, st->str, std::move(verifies)});
        }
    }

    // 프로젝트 전체에서의 부재는 모든 입력을 검사한 뒤에만 의미가 있다.
    void finish(const std::string& target, bool require_non_empty = true) {
        if (require_non_empty && all_inputs && rows.empty() && issues.empty())
            issue({target, {}, {}, {}}, "E_TRACE_EMPTY", "no trace IDs found in the selected sources or inventory");
        for (const auto& [tid, tsite] : seen_test_ids) {
            if (rows.contains(tid)) {
                issue(tsite, "E_TRACE_CONFLICT",
                      tid + " cannot be used as both a test ID and a requirement or risk control", tid);
            }
        }
        for (const auto& ev : evidence_records) {
            if (ev.status != "passed") {
                issue(ev.site, "E_TRACE_EVIDENCE_FAILED",
                      "external evidence " + ev.test_id + " did not pass (status=" + ev.status + ")", ev.test_id);
            }
            for (const auto& vid : ev.verifies) {
                const auto it = rows.find(vid);
                if (it != rows.end()) {
                    it->second.evidence.push_back(ev);
                }
                if (all_inputs && (it == rows.end() || (!it->second.required && it->second.implementations.empty()))) {
                    issue(ev.site, "E_TRACE_EVIDENCE_UNKNOWN_ID", "unknown trace ID in evidence: " + vid, vid);
                }
            }
        }
        for (const auto& [id, row] : rows) {
            for (const auto& impl : row.implementations) {
                if (impl.kind != row.kind())
                    issue(impl.site, "E_TRACE_CONFLICT",
                          id + " expects " + std::string(row.kind()) + ", found " + impl.kind, id);
                else if (impl.hazard != row.hazard())
                    issue(impl.site, "E_TRACE_CONFLICT",
                          id + " expects hazard " + std::string(row.hazard()) + ", found " + impl.hazard, id);
            }
            if (!all_inputs) continue;
            if (!row.external && row.implementations.empty()) {
                const Site& origin = row.required ? *row.required : row.tests.front();
                issue(origin, "E_TRACE_IMPLEMENTATION", "no implementation for " + id, id);
            }
            const bool has_passing_ev =
                std::ranges::any_of(row.evidence, [](const EvidenceResult& e) { return e.status == "passed"; });
            if (row.tests.empty() && !has_passing_ev) {
                const Site& origin = !row.implementations.empty() ? row.implementations.front().site : *row.required;
                issue(origin, "E_TRACE_TEST", "no verification test for " + id, id);
            }
        }
    }
};

void print_evidence_json(std::ostream& os, const EvidenceResult& ev, bool include_verifies,
                         const std::function<std::string(const std::string&)>& format_path = {}) {
    const std::string ev_file = format_path ? format_path(ev.site.file) : ev.site.file;
    os << '{' << json_file_field(ev_file) << ",\"suite\":" << json_quoted(ev.suite);
    if (!ev.target.empty()) os << ",\"target\":" << json_quoted(ev.target);
    os << ",\"test_id\":" << json_quoted(ev.test_id) << ",\"function\":" << json_quoted(ev.function)
       << ",\"status\":" << json_quoted(ev.status);
    if (include_verifies) {
        os << ",\"verifies\":[";
        for (std::size_t i = 0; i < ev.verifies.size(); ++i) {
            if (i) os << ',';
            os << json_quoted(ev.verifies[i]);
        }
        os << ']';
    }
    os << '}';
}

// 요구사항마다 구현 위치와 검증 테스트를 함께 내보낸다. 누락 진단도 별도 배열에 담아 편집기가 결과 행과 연결할 수 있게 한다.
void print_json(std::ostream& os, const Index& index,
                const std::function<std::string(const std::string&)>& format_path = {}) {
    auto formatted_site = [&](const Site& s) -> Site {
        if (!format_path) return s;
        Site copy = s;
        copy.file = format_path(s.file);
        return copy;
    };
    os << "{\"salusTrace\":1,\"allInputsChecked\":" << (index.all_inputs ? "true" : "false") << ",\"rows\":[";
    bool first = true;
    for (const auto& [id, row] : index.rows) {
        if (!first) os << ',';
        first = false;
        os << "{\"id\":" << json_quoted(id) << ",\"kind\":" << json_quoted(row.kind());
        if (row.kind() == "risk_control") os << ",\"hazard\":" << json_quoted(row.hazard());
        if (row.external) os << ",\"external\":true";
        if (row.parent) os << ",\"parent\":" << json_quoted(*row.parent);
        if (!row.groups.empty()) os << ",\"groups\":" << editor::json_ids(row.groups);
        if (row.required) os << ",\"inventory\":{" << site_fields(formatted_site(*row.required)) << '}';
        os << ",\"implementations\":[";
        for (std::size_t i = 0; i < row.implementations.size(); ++i) {
            if (i) os << ',';
            const auto& impl = row.implementations[i];
            os << '{' << site_fields(formatted_site(impl.site)) << ",\"kind\":" << json_quoted(impl.kind);
            if (!impl.hazard.empty()) os << ",\"hazard\":" << json_quoted(impl.hazard);
            os << '}';
        }
        os << "],\"tests\":[";
        for (std::size_t i = 0; i < row.tests.size(); ++i) {
            if (i) os << ',';
            os << '{' << site_fields(formatted_site(row.tests[i])) << '}';
        }
        os << ']';
        if (!row.evidence.empty()) {
            os << ",\"evidence\":[";
            for (std::size_t i = 0; i < row.evidence.size(); ++i) {
                if (i) os << ',';
                print_evidence_json(os, row.evidence[i], false, format_path);
            }
            os << ']';
        }
        os << '}';
    }
    os << ']';
    if (index.has_evidence_inputs) {
        os << ",\"evidence\":[";
        for (std::size_t i = 0; i < index.evidence_records.size(); ++i) {
            if (i) os << ',';
            print_evidence_json(os, index.evidence_records[i], true, format_path);
        }
        os << ']';
    }
    os << ",\"errors\":[";
    for (std::size_t i = 0; i < index.issues.size(); ++i) {
        if (i) os << ',';
        const auto& issue = index.issues[i];
        os << '{' << site_fields(formatted_site(issue.site)) << ",\"code\":" << json_quoted(issue.code)
           << ",\"message\":" << json_quoted(issue.message);
        if (!issue.id.empty()) os << ",\"id\":" << json_quoted(issue.id);
        os << '}';
    }
    os << "]}\n";
}

void print_site(const char* role, const Site& site) {
    std::cout << "  " << role;
    if (site.test_id) std::cout << " [" << *site.test_id << ']';
    std::cout << ' ' << site.file << ':' << site.pos.line << ':' << site.pos.column << ' ' << site.name << '\n';
}

void print_text(const Index& index) {
    for (const auto& [id, row] : index.rows) {
        std::cout << id << " [" << row.kind();
        if (row.kind() == "risk_control") std::cout << ", hazard=" << row.hazard();
        if (row.external) std::cout << ", external";
        if (row.parent) std::cout << ", parent=" << *row.parent;
        if (!row.groups.empty()) {
            std::cout << ", groups=";
            bool first = true;
            for (const auto& g : row.groups) {
                if (!first) std::cout << ',';
                first = false;
                std::cout << g;
            }
        }
        std::cout << "]\n";
        for (const auto& impl : row.implementations) print_site("implementation", impl.site);
        for (const auto& test : row.tests) print_site("test", test);
        for (const auto& ev : row.evidence) {
            std::cout << "  evidence [" << ev.test_id << "] " << ev.status << ' ' << ev.suite << ' '
                      << ev.function << '\n';
        }
    }
    for (const auto& i : index.issues)
        std::cerr << diagnostic_line(i.site.file, {i.site.pos, i.code, i.message});
    std::cout << index.rows.size() << " IDs, " << index.issues.size() << " issues (static links";
    if (index.has_evidence_inputs) std::cout << ", " << index.evidence_records.size() << " evidence";
    std::cout << ")\n";
}
} // namespace

int trace_command(int argc, char** argv) {
    std::optional<std::string> inventory, target, range;
    std::vector<std::string> evidence_files;
    bool json = false;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--json" && !json) json = true;
        else if (arg == "--impact" && !range && i + 1 < argc && argv[i + 1][0] && argv[i + 1][0] != '-') range = argv[++i];
        else if (arg == "--requirements" && !inventory && i + 1 < argc && argv[i + 1][0] && argv[i + 1][0] != '-') inventory = argv[++i];
        else if (arg == "--evidence" && i + 1 < argc && argv[i + 1][0] && argv[i + 1][0] != '-') evidence_files.push_back(argv[++i]);
        else if (!arg.empty() && !arg.starts_with('-') && !target) target = arg;
        else { std::cerr << "salus trace: invalid option or extra path; see salus --help\n"; return 2; }
    }
    auto path = target.value_or(".");
    std::optional<std::string> root;
    if (project::is_manifest(path)) {
        try {
            const auto manifest = project::load(path);
            path = manifest.checks;
            root = project::module_root(manifest);
            if (!inventory && !range) inventory = manifest.requirements;
        } catch (const project::LoadError& e) {
            Index index;
            index.all_inputs = false;
            index.issue({e.file, {}, e.diagnostic.pos, {}}, e.diagnostic.code, e.diagnostic.message);
            if (json) print_json(std::cout, index); else print_text(index);
            return e.status;
        }
    }
    if (range) {
        if (inventory) { std::cerr << "salus trace: select either --impact or --requirements\n"; return 2; }
        if (!evidence_files.empty()) { std::cerr << "salus trace: select either --impact or --evidence\n"; return 2; }
        return impact_command(path, *range, json);
    }
    return trace_sources(path, inventory, json, root, evidence_files);
}

namespace {
Index build_trace_index(const std::string& path, const std::optional<std::string>& inventory,
                        const std::optional<std::string>& root, const std::vector<std::string>& evidence,
                        bool require_non_empty) {
    Index index;
    const auto input_error = [&](const std::string& file, const std::exception& e) {
        index.all_inputs = false;
        index.issue({file, {}, {}, {}}, "E_TRACE_IO", e.what());
        index.status = 2;
    };
    if (inventory) {
        try { index.inventory(*inventory); }
        catch (const std::exception& e) { input_error(*inventory, e); }
    }
    // test와 같이, 디렉터리를 범위로 주면 그 디렉터리가 범위 안 모든 소스의 모듈 뿌리다.
    std::optional<std::string> scope_root = root;
    std::error_code ec;
    if (!scope_root && std::filesystem::is_directory(path, ec)) scope_root = path;
    try {
        for (const auto& file : source_files(path)) {
            std::vector<modules::File> files;
            try { index.collect(file.string(), scope_root, files); }
            catch (const Diagnostic& d) {
                index.all_inputs = false;
                index.issue({modules::path_of(files, d, file.string()), {}, d.pos, {}}, d.code, d.message);
            } catch (const std::exception& e) { input_error(file.string(), e); }
        }
    } catch (const std::filesystem::filesystem_error& e) { input_error(path, e); }
    for (const auto& ev_path : evidence) {
        try { index.add_evidence(ev_path); }
        catch (const std::exception& e) { input_error(ev_path, e); }
    }
    index.finish(path, require_non_empty);
    return index;
}
} // namespace

// 지정한 검사 범위의 소스를 모두 읽고 목록과 대조한다. 일부 입력을 읽지 못했다면 전체 프로젝트에 구현이 없다고 단정할 수 없다.
int trace_sources(const std::string& path, const std::optional<std::string>& inventory, bool json,
                  const std::optional<std::string>& root, const std::vector<std::string>& evidence) {
    const Index index = build_trace_index(path, inventory, root, evidence, true);
    if (json) print_json(std::cout, index); else print_text(index);
    return index.status;
}

TraceReport collect_trace_report(const std::string& path, const std::optional<std::string>& inventory,
                                 const std::optional<std::string>& root, const std::vector<std::string>& evidence,
                                 bool emit_text, bool require_non_empty,
                                 const std::function<std::string(const std::string&)>& format_path) {
    const Index index = build_trace_index(path, inventory, root, evidence, require_non_empty);
    if (emit_text) print_text(index);

    TraceReport out;
    out.status = index.status;
    out.all_inputs_checked = index.all_inputs;
    out.evidence_records_count = index.evidence_records.size();
    out.has_evidence_inputs = index.has_evidence_inputs;

    std::ostringstream js;
    print_json(js, index, format_path);
    out.json = std::move(js).str();

    out.rows.reserve(index.rows.size());
    for (const auto& [id, row] : index.rows) {
        const bool has_passing_ev = std::ranges::any_of(
            row.evidence, [](const EvidenceResult& e) { return e.status == "passed"; });
        const bool is_impl = row.external || !row.implementations.empty();
        const bool is_ver = !row.tests.empty() || has_passing_ev;
        out.rows.push_back({
            id,
            std::string(row.kind()),
            std::string(row.hazard()),
            row.external,
            row.parent,
            {row.groups.begin(), row.groups.end()},
            row.implementations.size(),
            row.tests.size(),
            row.evidence.size(),
            has_passing_ev,
        });
        for (const auto& g : row.groups) {
            auto& gs = out.groups[g];
            ++gs.total;
            if (is_impl) ++gs.implemented;
            if (is_ver) ++gs.verified;
        }
    }

    out.issues.reserve(index.issues.size());
    for (const auto& issue : index.issues) {
        out.issues.push_back({
            issue.site.file,
            issue.site.pos.line,
            issue.site.pos.column,
            issue.code,
            issue.message,
            issue.id,
        });
    }
    return out;
}
} // namespace salus::cli
