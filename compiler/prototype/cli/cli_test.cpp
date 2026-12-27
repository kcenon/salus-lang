#include "cli_test.hpp"
#include "analysis.hpp"
#include "cli_file.hpp"
#include "cli_subcommands.hpp"
#include "editor_text.hpp"
#include "mir.hpp"
#include "mir_verify.hpp"
#include "modules.hpp"
#include "project.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <sstream>

namespace salus::cli {
namespace {
using editor::json_quoted;

struct Options {
    std::string engines = "mir";
    std::string target = ".";
    std::set<std::string> filters;
    std::optional<std::string> input;
    std::optional<std::string> verifies;
    std::optional<std::string> test_id;
    std::optional<std::string> root; // 프로젝트의 모듈 뿌리다. 없으면 범위로 받은 디렉터리나 파일의 디렉터리를 쓴다.
    std::optional<std::string> project; // --project로 받은 .salproj다. 범위는 넓히지 않고 모듈 뿌리만 정한다.
    std::optional<std::string> junit;
    bool list = false, json = false;
};

bool glob_match(std::string_view pattern, std::string_view text) {
    if (pattern.find('*') == std::string_view::npos && pattern.find('?') == std::string_view::npos) {
        return pattern == text;
    }
    std::size_t p = 0, t = 0, star = std::string_view::npos, match = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            match = t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++match;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

std::string xml_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (const char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&apos;"; break;
        default: out.push_back(c); break;
        }
    }
    return out;
}

Options options(int argc, char** argv) {
    Options opts;
    bool engine_set = false, target_set = false;
    for (int i = 2; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--list" && !opts.list) opts.list = true;
        else if (arg == "--json" && !opts.json) opts.json = true;
        else if (arg == "--filter" && i + 1 < argc) {
            const std::string name = argv[++i];
            if (name.empty() || name.starts_with('-')) throw std::runtime_error("--filter needs an exact test name");
            opts.filters.insert(name);
        } else if (arg == "--verifies" && !opts.verifies && i + 1 < argc) {
            opts.verifies = argv[++i];
            if (!valid_trace_id(*opts.verifies)) throw std::runtime_error("--verifies needs an exact trace ID");
        } else if (arg == "--test-id" && !opts.test_id && i + 1 < argc) {
            opts.test_id = argv[++i];
            if (!valid_trace_id(*opts.test_id)) throw std::runtime_error("--test-id needs an exact trace ID");
        } else if (arg == "--input" && !opts.input && i + 1 < argc) {
            opts.input = argv[++i];
        } else if (arg == "--project" && !opts.project && i + 1 < argc) {
            opts.project = argv[++i];
            if (!project::is_manifest(*opts.project)) throw std::runtime_error("--project expects a .salproj file");
        } else if ((arg.starts_with("--junit=") || (arg == "--junit" && i + 1 < argc)) && !opts.junit) {
            opts.junit = arg == "--junit" ? argv[++i] : arg.substr(8);
            if (opts.junit->empty()) throw std::runtime_error("--junit needs an output file path");
        } else if ((arg.starts_with("--engines=") || (arg == "--engines" && i + 1 < argc)) && !engine_set) {
            opts.engines = arg == "--engines" ? argv[++i] : arg.substr(10);
            if (opts.engines != "ast" && opts.engines != "mir" && opts.engines != "native" && opts.engines != "both")
                throw std::runtime_error("--engines expects ast, mir, native or both");
            engine_set = true;
        } else if (!arg.starts_with('-') && !target_set) {
            opts.target = arg;
            target_set = true;
        } else throw std::runtime_error("invalid test option or extra path; see salus --help");
    }
    return opts;
}

struct EngineSelection {
    bool ast = false;
    bool mir = false;
    bool native = false;
    bool any() const { return ast || mir || native; }
};

struct ExpectedError {
    int line = 1;
    bool line_bound = false;
    int column = 0; // 0 allows any column; >0 matches an exact 1-based scalar column.
    int directive_line = 1;
    std::string file_rel; // Empty matches entry file (pos.file == 0); non-empty matches relative path.
    std::string code;
    std::string message_substr;
};

struct FileDirectives {
    std::vector<ExpectedError> expect_errors;
    std::optional<std::string> stdin_inline;
    std::optional<std::string> stdin_file;
    std::optional<int> expect_exit;
    std::optional<std::string> expect_stdout;
    std::optional<std::string> expect_stderr;
    std::vector<std::string> expect_stderr_contains;
    std::vector<std::string> forbid_output;
    std::optional<std::vector<std::string>> expect_audit;
    std::optional<std::string> expect_panic;
    std::optional<EngineSelection> engines;
    int first_directive_line = 0;

    bool is_ui() const { return !expect_errors.empty(); }
    bool has_run_only() const {
        return stdin_inline.has_value() || stdin_file.has_value() || expect_exit.has_value() ||
               expect_stdout.has_value() || expect_stderr.has_value() || !expect_stderr_contains.empty() ||
               expect_audit.has_value() || expect_panic.has_value();
    }
    bool is_run() const { return has_run_only() || (!is_ui() && !forbid_output.empty()); }
};

struct RunExpectation {
    std::optional<int> expect_exit;
    std::optional<std::string> expect_stdout;
    std::optional<std::string> expect_stderr;
    std::vector<std::string> expect_stderr_contains;
    std::vector<std::string> forbid_output;
    std::optional<std::vector<std::string>> expect_audit;
    std::optional<std::string> expect_panic;
    std::filesystem::path base_dir;
};

std::string trim_ascii(std::string_view s) {
    std::size_t begin = 0;
    while (begin < s.size() && (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '\r' || s[begin] == '\n')) ++begin;
    std::size_t end = s.size();
    while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n')) --end;
    return std::string(s.substr(begin, end - begin));
}

std::string_view trim_left_horiz(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    return s;
}

EngineSelection parse_cli_engines(std::string_view value) {
    if (value == "ast") return {true, false, false};
    if (value == "mir") return {false, true, false};
    if (value == "native") return {false, false, true};
    if (value == "both") return {true, true, true};
    return {};
}

EngineSelection parse_directive_engines(std::string_view value, int line_no) {
    EngineSelection sel;
    std::size_t pos = 0;
    bool saw_any = false;
    while (pos <= value.size()) {
        const auto comma = value.find(',', pos);
        const std::size_t next = comma == std::string_view::npos ? value.size() : comma;
        const std::string token = trim_ascii(value.substr(pos, next - pos));
        if (token.empty()) {
            throw std::runtime_error("invalid engines directive on line " + std::to_string(line_no) +
                                     ": expected ast, mir, native or both");
        }
        saw_any = true;
        if (token == "ast") sel.ast = true;
        else if (token == "mir") sel.mir = true;
        else if (token == "native") sel.native = true;
        else if (token == "both") {
            sel.ast = true;
            sel.mir = true;
            sel.native = true;
        } else {
            throw std::runtime_error("invalid engines directive on line " + std::to_string(line_no) +
                                     ": expected ast, mir, native or both");
        }
        if (comma == std::string_view::npos) break;
        pos = comma + 1;
    }
    if (!saw_any || !sel.any()) {
        throw std::runtime_error("invalid engines directive on line " + std::to_string(line_no) +
                                 ": expected ast, mir, native or both");
    }
    return sel;
}

EngineSelection effective_engines(const Options& opts, const std::optional<EngineSelection>& file_engines) {
    const EngineSelection cli = parse_cli_engines(opts.engines);
    if (!file_engines) return cli;
    return {cli.ast && file_engines->ast, cli.mir && file_engines->mir, cli.native && file_engines->native};
}

std::vector<std::string> engine_names(const EngineSelection& sel) {
    std::vector<std::string> out;
    if (sel.ast) out.emplace_back("ast");
    if (sel.mir) out.emplace_back("mir");
    if (sel.native) out.emplace_back("native");
    return out;
}

std::string join_strings(const std::vector<std::string>& items, std::string_view sep) {
    std::string out;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i) out += sep;
        out += items[i];
    }
    return out;
}

std::string unsupported_reason(std::string_view requested, const EngineSelection& allowed) {
    return "not supported on engine " + std::string(requested) + " (directive allows " +
           join_strings(engine_names(allowed), ", ") + ")";
}

bool valid_error_code(std::string_view code) {
    if (code.size() < 3 || !code.starts_with("E_")) return false;
    for (std::size_t i = 2; i < code.size(); ++i) {
        const char c = code[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok) return false;
    }
    return true;
}

bool parse_positive_int(std::string_view text, int& out, int max_val = 1000000) {
    if (text.empty()) return false;
    int value = 0;
    const auto res = std::from_chars(text.data(), text.data() + text.size(), value);
    if (res.ec != std::errc{} || res.ptr != text.data() + text.size()) return false;
    if (value < 1 || value > max_val) return false;
    out = value;
    return true;
}

bool parse_nonneg_int(std::string_view text, int& out, int max_val) {
    if (text.empty()) return false;
    int value = 0;
    const auto res = std::from_chars(text.data(), text.data() + text.size(), value);
    if (res.ec != std::errc{} || res.ptr != text.data() + text.size()) return false;
    if (value < 0 || value > max_val) return false;
    out = value;
    return true;
}

bool valid_fixture_relpath(std::string_view rel) {
    if (rel.empty() || rel.front() == '/' || rel.front() == '\\') return false;
    if (rel.size() >= 2 && rel[1] == ':') return false;
    if (rel.find('\\') != std::string_view::npos) return false;
    std::size_t pos = 0;
    while (pos <= rel.size()) {
        const auto slash = rel.find('/', pos);
        const std::size_t end = slash == std::string_view::npos ? rel.size() : slash;
        const std::string_view seg = rel.substr(pos, end - pos);
        if (seg.empty() || seg == "." || seg == "..") return false;
        if (slash == std::string_view::npos) break;
        pos = slash + 1;
    }
    return true;
}

std::string strip_single_leading_space(std::string_view s) {
    std::string out(s);
    if (!out.empty() && out.front() == ' ') out.erase(out.begin());
    return out;
}

ExpectedError parse_expect_error(std::string_view raw, int line_no, bool has_code) {
    const std::string rest = trim_ascii(raw);
    std::size_t sp = 0;
    while (sp < rest.size() && rest[sp] != ' ' && rest[sp] != '\t') ++sp;
    const std::string_view head = std::string_view(rest).substr(0, sp);

    ExpectedError err;
    err.line = line_no;
    err.line_bound = has_code;
    err.directive_line = line_no;

    if (const auto colon = head.find(':'); colon != std::string_view::npos) {
        err.code = std::string(head.substr(0, colon));
        if (!parse_positive_int(head.substr(colon + 1), err.column)) {
            throw std::runtime_error("invalid expect-error directive on line " + std::to_string(line_no));
        }
    } else {
        err.code = std::string(head);
    }
    if (!valid_error_code(err.code)) {
        throw std::runtime_error("invalid expect-error directive on line " + std::to_string(line_no));
    }

    std::string tail = trim_ascii(std::string_view(rest).substr(sp));
    if (tail.starts_with("in ") || tail.starts_with("in\t")) {
        const std::string_view after_in = trim_left_horiz(std::string_view(tail).substr(2));
        std::size_t tok_end = 0;
        while (tok_end < after_in.size() && after_in[tok_end] != ' ' && after_in[tok_end] != '\t') ++tok_end;
        const std::string_view loc_tok = after_in.substr(0, tok_end);
        if (const auto sal_colon = loc_tok.find(".sal:"); sal_colon != std::string_view::npos) {
            if (has_code) {
                throw std::runtime_error("file-qualified expect-error directive on line " +
                                         std::to_string(line_no) + " must be on its own comment line");
            }
            const std::string_view rel = loc_tok.substr(0, sal_colon + 4);
            if (!valid_fixture_relpath(rel)) {
                throw std::runtime_error("invalid relative path in expect-error directive on line " +
                                         std::to_string(line_no));
            }
            const std::string_view pos_part = loc_tok.substr(sal_colon + 5);
            int target_line = 0;
            int target_col = 0;
            if (const auto col_sep = pos_part.find(':'); col_sep != std::string_view::npos) {
                if (!parse_positive_int(pos_part.substr(0, col_sep), target_line) ||
                    !parse_positive_int(pos_part.substr(col_sep + 1), target_col)) {
                    throw std::runtime_error("invalid file location in expect-error directive on line " +
                                             std::to_string(line_no));
                }
            } else if (!parse_positive_int(pos_part, target_line)) {
                throw std::runtime_error("invalid file location in expect-error directive on line " +
                                         std::to_string(line_no));
            }
            if (err.column > 0 && target_col > 0) {
                throw std::runtime_error("conflicting column specifiers in expect-error directive on line " +
                                         std::to_string(line_no));
            }
            err.file_rel = std::filesystem::path(rel).lexically_normal().generic_string();
            err.line = target_line;
            err.line_bound = true;
            if (target_col > 0) err.column = target_col;
            tail = trim_ascii(after_in.substr(tok_end));
        }
    }
    err.message_substr = std::move(tail);
    return err;
}

struct LineScan {
    bool has_code = false;
    std::optional<std::string_view> comment;
};

LineScan scan_line_comment(std::string_view line, bool& in_block_comment) {
    LineScan out;
    bool in_string = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (in_block_comment) {
            if (c == '*' && i + 1 < line.size() && line[i + 1] == '/') {
                in_block_comment = false;
                ++i;
            }
            continue;
        }
        if (in_string) {
            if (c == '\\' && i + 1 < line.size()) {
                ++i;
                continue;
            }
            if (c == '"') in_string = false;
            continue;
        }
        if (c == '"') {
            out.has_code = true;
            in_string = true;
            continue;
        }
        if (c == '/' && i + 1 < line.size()) {
            if (line[i + 1] == '/') {
                out.comment = line.substr(i + 2);
                return out;
            }
            if (line[i + 1] == '*') {
                in_block_comment = true;
                ++i;
                continue;
            }
        }
        if (c != ' ' && c != '\t') out.has_code = true;
    }
    return out;
}

void require_standalone_directive(bool has_code, std::string_view name, int line_no) {
    if (has_code) {
        throw std::runtime_error(std::string(name) + " directive on line " + std::to_string(line_no) +
                                 " must be on its own comment line");
    }
}

bool is_standalone_directive_segment(std::string_view seg) {
    static constexpr std::string_view kStandalone[] = {
        "stdin:",        "stdin-file:",  "expect-exit:",           "expect-stdout:", "expect-stderr:",
        "expect-stderr-contains:",       "forbid-output:",         "expect-audit:",  "expect-panic:",
        "engines:",
    };
    return std::ranges::any_of(kStandalone, [seg](std::string_view p) { return seg.starts_with(p); });
}

void append_line_directive(std::optional<std::string>& dst, std::string_view payload) {
    if (!dst) dst.emplace();
    *dst += strip_single_leading_space(payload);
    *dst += '\n';
}

FileDirectives parse_directives(std::string_view source) {
    FileDirectives d;
    bool in_block_comment = false;
    std::size_t pos = 0;
    int line_no = 0;
    while (pos <= source.size()) {
        const auto nl = source.find('\n', pos);
        const std::size_t end = nl == std::string_view::npos ? source.size() : nl;
        std::string_view line = source.substr(pos, end - pos);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        ++line_no;
        if (line_no == 1 && line.starts_with("\xEF\xBB\xBF")) line.remove_prefix(3);

        const LineScan scan = scan_line_comment(line, in_block_comment);
        if (scan.comment) {
            const std::string_view tail = *scan.comment;
            const std::string_view start = trim_left_horiz(tail);
            if (start.starts_with("stdin:")) {
                require_standalone_directive(scan.has_code, "stdin", line_no);
                append_line_directive(d.stdin_inline, start.substr(6));
                if (d.first_directive_line == 0) d.first_directive_line = line_no;
            } else if (start.starts_with("stdin-file:")) {
                require_standalone_directive(scan.has_code, "stdin-file", line_no);
                if (d.stdin_file.has_value()) {
                    throw std::runtime_error("duplicate stdin-file directive on line " + std::to_string(line_no));
                }
                const std::string rel = trim_ascii(start.substr(11));
                if (!valid_fixture_relpath(rel)) {
                    throw std::runtime_error("invalid stdin-file path on line " + std::to_string(line_no));
                }
                d.stdin_file = std::filesystem::path(rel).lexically_normal().generic_string();
                if (d.first_directive_line == 0) d.first_directive_line = line_no;
            } else if (start.starts_with("expect-exit:")) {
                require_standalone_directive(scan.has_code, "expect-exit", line_no);
                if (d.expect_exit.has_value()) {
                    throw std::runtime_error("duplicate expect-exit directive on line " + std::to_string(line_no));
                }
                const std::string raw_code = trim_ascii(start.substr(12));
                int code = 0;
                if (!parse_nonneg_int(raw_code, code, 255)) {
                    throw std::runtime_error("invalid expect-exit directive on line " + std::to_string(line_no) +
                                             ": expected integer 0..255");
                }
                d.expect_exit = code;
                if (d.first_directive_line == 0) d.first_directive_line = line_no;
            } else if (start.starts_with("expect-stdout:")) {
                require_standalone_directive(scan.has_code, "expect-stdout", line_no);
                append_line_directive(d.expect_stdout, start.substr(14));
                if (d.first_directive_line == 0) d.first_directive_line = line_no;
            } else if (start.starts_with("expect-stderr:")) {
                require_standalone_directive(scan.has_code, "expect-stderr", line_no);
                append_line_directive(d.expect_stderr, start.substr(14));
                if (d.first_directive_line == 0) d.first_directive_line = line_no;
            } else if (start.starts_with("expect-stderr-contains:")) {
                require_standalone_directive(scan.has_code, "expect-stderr-contains", line_no);
                std::string payload = strip_single_leading_space(start.substr(23));
                if (trim_ascii(payload).empty()) {
                    throw std::runtime_error("expect-stderr-contains directive on line " + std::to_string(line_no) +
                                             " must not be empty");
                }
                d.expect_stderr_contains.push_back(std::move(payload));
                if (d.first_directive_line == 0) d.first_directive_line = line_no;
            } else if (start.starts_with("forbid-output:")) {
                require_standalone_directive(scan.has_code, "forbid-output", line_no);
                std::string payload = strip_single_leading_space(start.substr(14));
                if (trim_ascii(payload).empty()) {
                    throw std::runtime_error("forbid-output directive on line " + std::to_string(line_no) +
                                             " must not be empty");
                }
                d.forbid_output.push_back(std::move(payload));
                if (d.first_directive_line == 0) d.first_directive_line = line_no;
            } else if (start.starts_with("expect-audit:")) {
                require_standalone_directive(scan.has_code, "expect-audit", line_no);
                if (!d.expect_audit) d.expect_audit.emplace();
                d.expect_audit->push_back(strip_single_leading_space(start.substr(13)));
                if (d.first_directive_line == 0) d.first_directive_line = line_no;
            } else if (start.starts_with("expect-panic:")) {
                require_standalone_directive(scan.has_code, "expect-panic", line_no);
                if (d.expect_panic.has_value()) {
                    throw std::runtime_error("duplicate expect-panic directive on line " + std::to_string(line_no));
                }
                d.expect_panic = trim_ascii(start.substr(13));
                if (d.first_directive_line == 0) d.first_directive_line = line_no;
            } else if (start.starts_with("engines:")) {
                require_standalone_directive(scan.has_code, "engines", line_no);
                if (d.engines.has_value()) {
                    throw std::runtime_error("duplicate engines directive on line " + std::to_string(line_no));
                }
                d.engines = parse_directive_engines(start.substr(8), line_no);
            } else {
                std::size_t seg_pos = 0;
                bool saw_expect_error = false;
                while (seg_pos <= tail.size()) {
                    const auto next_comment = tail.find("//", seg_pos);
                    const std::size_t seg_end = next_comment == std::string_view::npos ? tail.size() : next_comment;
                    const std::string_view seg = trim_left_horiz(tail.substr(seg_pos, seg_end - seg_pos));
                    if (seg.starts_with("expect-error:")) {
                        if (saw_expect_error) {
                            throw std::runtime_error("only one expect-error directive is allowed per line (line " +
                                                     std::to_string(line_no) + ")");
                        }
                        d.expect_errors.push_back(parse_expect_error(seg.substr(13), line_no, scan.has_code));
                        if (d.first_directive_line == 0) d.first_directive_line = line_no;
                        saw_expect_error = true;
                    } else if (is_standalone_directive_segment(seg)) {
                        throw std::runtime_error("directive must start its own comment line (line " +
                                                 std::to_string(line_no) + ")");
                    }
                    if (next_comment == std::string_view::npos) break;
                    seg_pos = next_comment + 2;
                }
            }
        }

        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }

    if (d.stdin_inline.has_value() && d.stdin_file.has_value()) {
        throw std::runtime_error("cannot combine stdin and stdin-file directives");
    }
    if (d.is_ui() && d.has_run_only()) {
        throw std::runtime_error("cannot combine expect-error with runtime directives");
    }
    if (d.expect_panic.has_value() && d.expect_exit.has_value() && *d.expect_exit == 0) {
        throw std::runtime_error("cannot combine expect-panic with expect-exit: 0");
    }
    if (d.is_ui() && d.engines.has_value()) {
        throw std::runtime_error("engines directive cannot be combined with expect-error");
    }
    return d;
}

bool matches_filter(const Options& opts, std::string_view name, std::set<std::string>& matched) {
    if (opts.filters.empty()) {
        matched.insert(std::string(name));
        return true;
    }
    bool filter_hit = false;
    for (const auto& pat : opts.filters) {
        if (glob_match(pat, name)) {
            matched.insert(pat);
            filter_hit = true;
        }
    }
    return filter_hit;
}

struct Case {
    std::string file, name;
    Position pos;
    std::string status;
    std::optional<Diagnostic> failure;
    std::set<std::string> verifies;
    std::optional<std::string> test_id;
    std::string failure_file; // 실패 위치가 가져온 모듈에 있을 때 그 파일이며, 그 밖에는 비어 있다.
    double duration_sec = 0.0;
    std::vector<std::string> engines;
    std::string reason;
};

struct Report {
    std::vector<Case> cases;
    std::vector<std::pair<std::string, Diagnostic>> errors;
    int exit_code = 0;
};

mir::NativeTestOutput interpret(const detail::Analysis& analysis, const mir::Module* module,
                                const std::vector<modules::File>& files, const std::string& input,
                                std::optional<Diagnostic>& panic) {
    std::istringstream in(input);
    std::ostringstream out, err;
    RunOptions opts;
    opts.input = &in;
    opts.result_trace = &err;
    EntryOutcome outcome{};
    try {
        if (module) outcome = mir::run(*module, out, err, nullptr, opts);
        else outcome = detail::execute_checked(analysis, out, err, opts);
    } catch (const Diagnostic& d) {
        if (d.code != "E_RUNTIME") throw;
        panic = d;
        // 네이티브 런타임과 같은 파일 경로를 써야 세 엔진의 오류 출력을 바이트 단위로 비교할 수 있다.
        err << diagnostic_line(modules::path_of(files, d, files.front().path), d);
    }
    return {panic ? 1 : outcome.status(), std::move(out).str(), std::move(err).str()};
}

std::filesystem::path fixture_base_dir(const std::string& entry_file) {
    const std::filesystem::path parent = std::filesystem::path(entry_file).parent_path();
    return parent.empty() ? std::filesystem::path(".") : parent;
}

std::string fixture_relpath(const std::vector<modules::File>& files, std::uint32_t file_idx,
                            const std::filesystem::path& base_dir) {
    namespace fs = std::filesystem;
    const fs::path file_path(files[file_idx].path);
    const fs::path norm_base = (base_dir.empty() ? fs::path(".") : base_dir).lexically_normal();
    fs::path rel;
    if (norm_base == "." && file_path.is_relative()) {
        const fs::path norm_file = file_path.lexically_normal();
        if (!norm_file.empty() && *norm_file.begin() != "..") rel = norm_file;
    } else {
        rel = file_path.lexically_normal().lexically_relative(norm_base);
    }
    if (rel.empty() || rel.is_absolute() || *rel.begin() == "..") {
        std::error_code ec;
        const fs::path cp = fs::weakly_canonical(file_path, ec);
        const fs::path cb = fs::weakly_canonical(norm_base, ec);
        if (!ec) rel = cp.lexically_relative(cb);
    }
    if (rel.empty() || rel.is_absolute() || *rel.begin() == "..") {
        return file_path.filename().generic_string();
    }
    return rel.generic_string();
}

std::string_view strip_result_trace_line(std::string_view err) {
    for (const std::string_view fixed : {"result unit\n", "result Result<void>:ok\n", "result Result<void>:err\n"}) {
        if (err.ends_with(fixed)) {
            err.remove_suffix(fixed.size());
            return err;
        }
    }
    if (err.ends_with('\n') && err.size() > 1) {
        const auto prev_nl = err.rfind('\n', err.size() - 2);
        const std::size_t line_start = prev_nl == std::string_view::npos ? 0 : prev_nl + 1;
        const std::string_view last = err.substr(line_start, err.size() - 1 - line_start);
        if (last.starts_with("result i32:")) {
            const std::string_view num = last.substr(std::string_view("result i32:").size());
            int value{};
            if (!num.empty()) {
                const auto parsed = std::from_chars(num.data(), num.data() + num.size(), value);
                if (parsed.ec == std::errc{} && parsed.ptr == num.data() + num.size()) {
                    return err.substr(0, line_start);
                }
            }
        }
    }
    return err;
}

bool starts_with_diag_line_col(std::string_view rest) {
    const char* p = rest.data();
    const char* end = rest.data() + rest.size();
    int row = 0, col = 0;
    auto [rp, rc] = std::from_chars(p, end, row);
    if (rc != std::errc{} || row < 1 || rp == end || *rp != ':') return false;
    auto [cp, cc] = std::from_chars(rp + 1, end, col);
    return cc == std::errc{} && col >= 1 && cp < end && *cp == ':';
}

std::string normalize_fixture_stderr(std::string_view err, const std::vector<modules::File>& files,
                                     const std::filesystem::path& base_dir) {
    const std::string_view stripped = strip_result_trace_line(err);
    std::string out;
    out.reserve(stripped.size());
    std::size_t pos = 0;
    while (pos < stripped.size()) {
        const auto nl = stripped.find('\n', pos);
        const std::size_t end = nl == std::string_view::npos ? stripped.size() : nl + 1;
        const std::string_view line = stripped.substr(pos, end - pos);
        std::optional<std::uint32_t> best_idx;
        std::size_t best_len = 0;
        for (std::uint32_t i = 0; i < files.size(); ++i) {
            const std::string& path = files[i].path;
            if (line.size() > path.size() && line.starts_with(path) && line[path.size()] == ':' &&
                starts_with_diag_line_col(line.substr(path.size() + 1))) {
                if (path.size() > best_len) {
                    best_len = path.size();
                    best_idx = i;
                }
            }
        }
        if (best_idx) {
            out += fixture_relpath(files, *best_idx, base_dir);
            out += line.substr(best_len);
        } else {
            out += line;
        }
        pos = end;
    }
    return out;
}

std::string resolve_fixture_input(const std::string& entry_file, const FileDirectives& directives,
                                  const std::string& default_input) {
    if (directives.stdin_inline.has_value()) return *directives.stdin_inline;
    if (!directives.stdin_file.has_value()) return default_input;
    if (!valid_fixture_relpath(*directives.stdin_file)) {
        throw std::runtime_error("invalid stdin-file path: " + *directives.stdin_file);
    }
    namespace fs = std::filesystem;
    const fs::path base_dir = fixture_base_dir(entry_file);
    std::error_code ec;
    const fs::path canon_base = fs::canonical(base_dir, ec);
    if (ec) throw std::runtime_error("cannot resolve fixture base directory for stdin-file");
    const fs::path cand = base_dir / fs::path(*directives.stdin_file);
    const fs::path canon_cand = fs::canonical(cand, ec);
    if (ec || !fs::is_regular_file(canon_cand, ec)) {
        throw std::runtime_error("cannot read stdin-file: " + *directives.stdin_file);
    }
    const fs::path rel = canon_cand.lexically_relative(canon_base);
    if (rel.empty() || rel == "." || *rel.begin() == ".." || rel.is_absolute()) {
        throw std::runtime_error("stdin-file escapes fixture directory: " + *directives.stdin_file);
    }
    const auto bytes = read_file(canon_cand.string());
    if (!bytes) throw std::runtime_error("cannot read stdin-file: " + *directives.stdin_file);
    return *bytes;
}

// 런타임의 종료 레코드만이 네이티브 패닉을 식별할 수 있다. 프로그램 출력과
// 감사 바이트는 내부적으로 비교되며 테스트 보고서에 복사되지 않는다.
// 오류 줄은 연결한 소스 중 하나의 경로로 시작한다. 경로가 다른 경로의 접미사일 수 있으므로 줄 맨 앞에서만 맞춘다.
// 실제 `: [E_RUNTIME] ` 진단 줄이 없으면 패닉으로 간주하지 않는다(비정상 exit(1) 위장 방지).
std::optional<Diagnostic> native_panic(const std::string& err, const std::vector<modules::File>& files) {
    std::size_t best = err.npos, length = 0;
    Position best_pos{};
    for (std::uint32_t i = 0; i < files.size(); ++i) {
        const std::string prefix = files[i].path + ':';
        for (auto at = err.rfind(prefix); at != err.npos; at = at ? err.rfind(prefix, at - 1) : err.npos) {
            if (at != 0 && err[at - 1] != '\n') continue;
            const char* start = err.data() + at + prefix.size();
            const char* end = err.data() + err.size();
            int row{}, col{};
            auto [p, rc] = std::from_chars(start, end, row);
            if (rc != std::errc{} || row < 1 || p == end || *p != ':') continue;
            auto [q, cc] = std::from_chars(p + 1, end, col);
            if (cc != std::errc{} || col <= 0 || !std::string_view(q, end - q).starts_with(": [E_RUNTIME] ")) continue;
            if (best == err.npos || at > best || (at == best && prefix.size() > length)) {
                best = at;
                length = prefix.size();
                best_pos = {row, col, i};
            }
            break;
        }
    }
    if (best == err.npos) return std::nullopt;
    return Diagnostic{best_pos, "E_RUNTIME", "native test panicked"};
}

std::vector<std::string> extract_audits(std::string_view err) {
    std::vector<std::string> audits;
    std::size_t pos = 0;
    while (pos < err.size()) {
        const auto nl = err.find('\n', pos);
        const std::size_t end = nl == std::string_view::npos ? err.size() : nl;
        std::string_view line = err.substr(pos, end - pos);
        if (line.starts_with("audit:")) {
            audits.emplace_back(line.substr(6));
        }
        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return audits;
}

std::string join_audit_lines(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) {
        out += item;
        out += '\n';
    }
    return out;
}

// 프로세스 종료 상태와 두 출력 스트림을 각각 대조한다. 단언의 성공 여부만 보면 감사 기록이나 반환값의 차이가 가려진다.
std::optional<Diagnostic> compare(const mir::NativeTestOutput& a, const mir::NativeTestOutput& b,
                                  Position pos, std::string engines) {
    const char* part;
    if (a.status != b.status) part = "termination status";
    else if (a.out != b.out) part = "standard output";
    else if (a.err != b.err) part = "audit, diagnostic or return value";
    else return std::nullopt;
    return Diagnostic{pos, "E_TEST_DIFF", std::move(engines) + " differ in " + part};
}

// 한 테스트에 같은 입력을 주고 선택한 엔진들(AST·MIR·네이티브)의 관측을 이웃한 엔진끼리 비교한다. 첫 차이를 보존해 실패 위치를 읽을 수 있게 한다.
void exercise(Case& test, detail::Analysis& analysis, const mir::Module* module, const EngineSelection& sel,
              const std::string& driver, const std::string& input, const std::vector<modules::File>& files,
              const RunExpectation* expect = nullptr) {
    test.engines = engine_names(sel);
    std::optional<Diagnostic> panic;
    bool has_prev = false;
    std::string prev_name;
    mir::NativeTestOutput observed{};
    if (sel.ast) {
        observed = interpret(analysis, nullptr, files, input, panic);
        has_prev = true;
        prev_name = "AST";
    }
    if (sel.mir) {
        std::optional<Diagnostic> vm_panic;
        auto vm = interpret(analysis, module, files, input, vm_panic);
        if (has_prev) test.failure = compare(observed, vm, test.pos, prev_name + " and MIR");
        observed = std::move(vm);
        panic = std::move(vm_panic);
        has_prev = true;
        prev_name = "MIR";
    }
    if (sel.native) {
        RunOptions opts;
        opts.result_trace = &std::cerr; // 생성된 바이너리는 자신의 결과를 캡처된 stderr에 기록한다.
        auto native = mir::run_native_test(*module, test.file, driver, input, opts);
        if (has_prev && !test.failure) test.failure = compare(observed, native, test.pos, prev_name + " and native");
        if (native.status == 1 && !panic && !native.err.ends_with("result Result<void>:err\n")) {
            panic = native_panic(native.err, files);
            if (!panic && !test.failure) {
                test.failure = Diagnostic{test.pos, "E_TEST_RESULT",
                                          "native test exited with status 1 without [E_RUNTIME] diagnostic"};
            }
        } else if (native.status != 0 && native.status != 1 && !test.failure) {
            test.failure = Diagnostic{test.pos, "E_TEST_RESULT",
                                      "native test exited abnormally with status " + std::to_string(native.status)};
        }
        observed = std::move(native);
    }
    if (!test.failure) {
        const std::filesystem::path base_dir =
            (expect && !expect->base_dir.empty()) ? expect->base_dir : fixture_base_dir(test.file);
        auto check_expectations = [&]() {
            if (!expect) return;
            const std::string norm_err = normalize_fixture_stderr(observed.err, files, base_dir);
            if (!test.failure && expect->expect_stdout.has_value() && observed.out != *expect->expect_stdout) {
                test.failure = Diagnostic{test.pos, "E_TEST_RESULT",
                                          "stdout mismatch: expected " + json_quoted(*expect->expect_stdout) +
                                              ", got " + json_quoted(observed.out)};
            }
            if (!test.failure && expect->expect_stderr.has_value() && norm_err != *expect->expect_stderr) {
                test.failure = Diagnostic{test.pos, "E_TEST_RESULT",
                                          "stderr mismatch: expected " + json_quoted(*expect->expect_stderr) +
                                              ", got " + json_quoted(norm_err)};
            }
            if (!test.failure) {
                for (const auto& expected_substr : expect->expect_stderr_contains) {
                    if (norm_err.find(expected_substr) == std::string::npos) {
                        test.failure = Diagnostic{test.pos, "E_TEST_RESULT",
                                                  "stderr missing expected text: " + json_quoted(expected_substr)};
                        break;
                    }
                }
            }
            if (!test.failure) {
                for (const auto& forbidden : expect->forbid_output) {
                    if (observed.out.find(forbidden) != std::string::npos ||
                        norm_err.find(forbidden) != std::string::npos) {
                        test.failure = Diagnostic{test.pos, "E_TEST_RESULT",
                                                  "forbidden output appeared: " + json_quoted(forbidden)};
                        break;
                    }
                }
            }
            if (!test.failure && expect->expect_audit.has_value()) {
                const auto actual_audits = extract_audits(observed.err);
                if (actual_audits != *expect->expect_audit) {
                    test.failure = Diagnostic{test.pos, "E_TEST_RESULT",
                                              "audit mismatch: expected " +
                                                  json_quoted(join_audit_lines(*expect->expect_audit)) + ", got " +
                                                  json_quoted(join_audit_lines(actual_audits))};
                }
            }
        };

        auto validate_normal_outcome = [&](bool check_success) {
            if (analysis.main->result.name == "i32") {
                const std::string_view prefix = "result i32:";
                const auto at = observed.err.rfind(prefix);
                int value{};
                if (at == std::string::npos || !observed.err.ends_with('\n'))
                    throw std::runtime_error("test engine did not report an i32 result");
                const char* end = observed.err.data() + observed.err.size() - 1;
                const auto parsed = std::from_chars(observed.err.data() + at + prefix.size(), end, value);
                if (parsed.ec != std::errc{} || parsed.ptr != end) throw std::runtime_error("invalid i32 test result");
                if (check_success && value != 0)
                    test.failure = Diagnostic{test.pos, "E_TEST_RESULT", "test returned a nonzero i32"};
            } else if (analysis.main->result.name.starts_with("Result")) {
                if (observed.err.ends_with("result Result<void>:err\n")) {
                    if (check_success) test.failure = Diagnostic{test.pos, "E_TEST_RESULT", "test returned an Err Result"};
                } else if (!observed.err.ends_with("result Result<void>:ok\n")) {
                    throw std::runtime_error("test engine did not report a Result outcome");
                }
            } else if (!observed.err.ends_with("result unit\n")) {
                throw std::runtime_error("test engine did not report a void result");
            }
        };

        if (expect && expect->expect_panic.has_value()) {
            if (!panic) {
                test.failure = Diagnostic{test.pos, "E_TEST_RESULT", "expected runtime panic, but program exited normally"};
            } else if (!expect->expect_panic->empty() && observed.err.find(*expect->expect_panic) == std::string::npos) {
                test.failure = Diagnostic{test.pos, "E_TEST_RESULT",
                                          "panic output missing expected text: " + *expect->expect_panic};
            } else if (expect->expect_exit.has_value() && observed.status != *expect->expect_exit) {
                test.failure = Diagnostic{test.pos, "E_TEST_RESULT",
                                          "exit status mismatch: expected " + std::to_string(*expect->expect_exit) +
                                              ", got " + std::to_string(observed.status)};
            }
            check_expectations();
        } else if (expect && expect->expect_exit.has_value()) {
            if (!panic) validate_normal_outcome(false);
            if (!test.failure && observed.status != *expect->expect_exit) {
                test.failure = Diagnostic{test.pos, "E_TEST_RESULT",
                                          "exit status mismatch: expected " + std::to_string(*expect->expect_exit) +
                                              ", got " + std::to_string(observed.status)};
            } else if (!test.failure && *expect->expect_exit == 0 && panic) {
                test.failure = std::move(panic);
            }
            check_expectations();
        } else {
            if (panic) test.failure = std::move(panic);
            else validate_normal_outcome(true);
            check_expectations();
        }
    }
    test.status = test.failure ? "failed" : "passed";
    if (test.failure && test.failure->pos.file != 0)
        test.failure_file = modules::path_of(files, *test.failure, test.file);
}

struct TestTarget {
    std::string entry;
    std::optional<std::string> root;
    std::string case_name;
    std::optional<std::string> discovery_error;
};

void run_declarative_ui(const TestTarget& target, std::string source, const FileDirectives& directives,
                        const Options& opts, Report& report, std::set<std::string>& matched,
                        std::vector<modules::File>& files) {
    if (opts.verifies || opts.test_id) return;
    const std::string& file = target.entry;
    if (!matches_filter(opts, target.case_name, matched)) return;

    Case test{file, target.case_name, {directives.first_directive_line, 1, 0}, "listed", {}, {}, {}, {}, 0.0, {}, {}};
    if (!opts.list) {
        const auto t0 = std::chrono::steady_clock::now();
        std::vector<Diagnostic> actual;
        try {
            const Program program = modules::load(file, std::move(source), opts.root, files);
            detail::collect_diagnostics(program, false, 64, actual);
            if (actual.empty()) {
                detail::Callers callers;
                const auto analysis = detail::analyze(program, false, &callers);
                salus::cli_sub::enforce_safety_class(program, &analysis, &callers, std::nullopt);
            }
        } catch (const Diagnostic& d) {
            actual.push_back(d);
        }

        const std::filesystem::path base_dir = fixture_base_dir(file);
        std::vector<bool> used(actual.size(), false);
        for (const auto& exp : directives.expect_errors) {
            std::optional<std::size_t> hit;
            for (std::size_t j = 0; j < actual.size(); ++j) {
                if (used[j]) continue;
                const Diagnostic& d = actual[j];
                if (d.code != exp.code) continue;
                if (exp.file_rel.empty()) {
                    if (d.pos.file != 0) continue;
                } else {
                    if (d.pos.file == 0 || fixture_relpath(files, d.pos.file, base_dir) != exp.file_rel) continue;
                }
                if (exp.line_bound && d.pos.line != exp.line) continue;
                if (exp.column > 0 && d.pos.column != exp.column) continue;
                if (!exp.message_substr.empty() && d.message.find(exp.message_substr) == std::string::npos) continue;
                hit = j;
                break;
            }
            if (!hit) {
                std::ostringstream msg;
                msg << "expected diagnostic [" << exp.code << "]";
                if (!exp.file_rel.empty()) msg << " in " << exp.file_rel;
                if (exp.line_bound) msg << " on line " << exp.line;
                if (exp.column > 0) msg << " column " << exp.column;
                if (!exp.message_substr.empty()) msg << " containing " << json_quoted(exp.message_substr);
                msg << ", but ";
                if (actual.empty()) {
                    msg << "compilation succeeded with no diagnostics";
                } else {
                    const Diagnostic& first = actual.front();
                    msg << "got [" << first.code << "]";
                    if (first.pos.file != 0) msg << " in " << fixture_relpath(files, first.pos.file, base_dir);
                    msg << " on line " << first.pos.line << " column " << first.pos.column << ": " << first.message;
                }
                const int fail_line = exp.file_rel.empty() ? exp.line : exp.directive_line;
                const int fail_col = exp.file_rel.empty() ? std::max(1, exp.column) : 1;
                test.failure = Diagnostic{{fail_line, fail_col, 0}, "E_TEST_RESULT", msg.str()};
                break;
            }
            used[*hit] = true;
        }
        if (!test.failure) {
            for (std::size_t j = 0; j < actual.size(); ++j) {
                if (!used[j]) {
                    test.failure = Diagnostic{actual[j].pos, "E_TEST_RESULT",
                                              "unexpected diagnostic [" + actual[j].code + "] on line " +
                                                  std::to_string(actual[j].pos.line) + ": " + actual[j].message};
                    if (test.failure->pos.file != 0)
                        test.failure_file = modules::path_of(files, *test.failure, file);
                    break;
                }
            }
        }
        if (!test.failure && !directives.forbid_output.empty()) {
            std::string rendered;
            for (const auto& d : actual) {
                rendered += diagnostic_line(modules::path_of(files, d, file), d);
            }
            for (const auto& forbidden : directives.forbid_output) {
                if (rendered.find(forbidden) != std::string::npos) {
                    test.failure = Diagnostic{{directives.first_directive_line, 1, 0},
                                              "E_TEST_RESULT",
                                              "forbidden output appeared: " + json_quoted(forbidden)};
                    break;
                }
            }
        }
        const auto t1 = std::chrono::steady_clock::now();
        test.duration_sec = std::chrono::duration<double>(t1 - t0).count();
        test.status = test.failure ? "failed" : "passed";
        if (test.failure) report.exit_code = std::max(1, report.exit_code);
    }
    report.cases.push_back(std::move(test));
}

// 테스트 소스 하나를 시작 소스로 연결한다. 실행하는 #[test]는 이 소스의 함수뿐이며, 가져온 모듈의 테스트는
// 그 모듈을 직접 검사할 때 실행한다. files는 진단 위치를 경로로 바꾸도록 호출자에게 남긴다.
void run_file(const TestTarget& target, const Options& opts, const std::string& input, const std::string& driver,
              Report& report, std::set<std::string>& matched, std::vector<modules::File>& files) {
    const std::string& file = target.entry;
    auto source = read_file(file);
    if (!source) throw std::runtime_error("cannot read test source");
    Options file_opts = opts;
    if (target.root) file_opts.root = target.root;
    const FileDirectives directives = parse_directives(*source);
    if (directives.is_ui()) {
        run_declarative_ui(target, std::move(*source), directives, file_opts, report, matched, files);
        return;
    }

    const EngineSelection sel = effective_engines(file_opts, directives.engines);
    if (directives.is_run()) {
        const std::string run_input = resolve_fixture_input(file, directives, input);
        const Program program = modules::load(file, std::move(*source), file_opts.root, files);
        detail::Callers callers;
        auto analysis = detail::analyze(program, true, &callers);
        salus::cli_sub::enforce_safety_class(program, &analysis, &callers, std::nullopt);
        if (!analysis.main || analysis.main->pos.file != 0)
            throw std::runtime_error("declarative run test requires an entry function in " + file);
        if (file_opts.verifies && !analysis.main->trace.verifies.contains(*file_opts.verifies)) return;
        if (file_opts.test_id) return;
        if (!matches_filter(file_opts, target.case_name, matched)) return;

        Case test{file, target.case_name, analysis.main->pos, "listed", {}, analysis.main->trace.verifies, {}, {}, 0.0, {}, {}};
        if (!file_opts.list) {
            if (!sel.any()) {
                test.status = "unsupported";
                test.reason = unsupported_reason(file_opts.engines, *directives.engines);
            } else {
                std::optional<mir::Module> module;
                if (sel.mir || sel.native) {
                    module = mir::lower(program, analysis);
                    if (files.size() > 1) for (const auto& f : files) module->sources.push_back(f.path);
                }
                const RunExpectation expect{
                    directives.expect_exit,
                    directives.expect_stdout,
                    directives.expect_stderr,
                    directives.expect_stderr_contains,
                    directives.forbid_output,
                    directives.expect_audit,
                    directives.expect_panic,
                    fixture_base_dir(file),
                };
                const auto t0 = std::chrono::steady_clock::now();
                exercise(test, analysis, module ? &*module : nullptr, sel, driver, run_input, files, &expect);
                const auto t1 = std::chrono::steady_clock::now();
                test.duration_sec = std::chrono::duration<double>(t1 - t0).count();
                if (test.failure) report.exit_code = std::max(1, report.exit_code);
            }
        }
        report.cases.push_back(std::move(test));
        return;
    }

    const Program program = modules::load(file, std::move(*source), file_opts.root, files);
    detail::Callers callers;
    auto analysis = detail::analyze(program, false, &callers);
    salus::cli_sub::enforce_safety_class(program, &analysis, &callers, std::nullopt);
    std::optional<mir::Module> module;
    bool has_file0_test = false;
    std::size_t mir_index = 0;
    for (std::size_t i = 0; i < program.functions.size(); ++i) {
        const auto& fn = program.functions[i];
        if (fn.pos.file != 0) break; // 시작 소스의 함수가 먼저 온다.
        if (fn.type_parameter) continue;
        const std::size_t current_mir_index = mir_index++;
        if (!fn.is_test) continue;
        has_file0_test = true;
        if (file_opts.verifies && !fn.trace.verifies.contains(*file_opts.verifies)) continue;
        if (file_opts.test_id && fn.trace.test_id != file_opts.test_id) continue;
        if (!matches_filter(file_opts, fn.name, matched)) continue;
        Case test{file, fn.name, fn.pos, "listed", {}, fn.trace.verifies, fn.trace.test_id, {}, 0.0, {}, {}};
        if (!file_opts.list) {
            if (!sel.any()) {
                test.status = "unsupported";
                test.reason = unsupported_reason(file_opts.engines, *directives.engines);
            } else {
                analysis.main = &fn;
                if (sel.mir || sel.native) {
                    if (!module) {
                        module = mir::lower(program, analysis);
                        if (files.size() > 1) for (const auto& f : files) module->sources.push_back(f.path);
                    }
                    module->entry = current_mir_index; // 최상위 비중립 함수의 MIR 인덱스를 유지한다.
                    module->result_main = detail::is_main_result(analysis.signatures.at(&fn).result);
                }
                const auto t0 = std::chrono::steady_clock::now();
                exercise(test, analysis, module ? &*module : nullptr, sel, driver, input, files);
                const auto t1 = std::chrono::steady_clock::now();
                test.duration_sec = std::chrono::duration<double>(t1 - t0).count();
                if (test.failure) report.exit_code = std::max(1, report.exit_code);
            }
        }
        report.cases.push_back(std::move(test));
    }
    if (directives.engines.has_value() && !has_file0_test) {
        throw std::runtime_error(
            "engines directive requires expect-stdout, expect-audit, expect-panic, expect-exit, "
            "expect-stderr, forbid-output, or #[test] functions");
    }
}

void json_pos(std::ostream& os, Position p) {
    os << "\"line\":" << p.line << ",\"column\":" << p.column;
}
void json_issue(std::ostream& os, const Diagnostic& d) {
    json_pos(os, d.pos);
    os << ",\"code\":" << json_quoted(d.code) << ",\"message\":" << json_quoted(d.message);
}

struct ReportSummary {
    std::string engines_label;
    std::vector<std::string> engine_sets;
    std::size_t passed = 0;
    std::size_t failed = 0;
    std::size_t unsupported = 0;
    std::size_t without_ast = 0;
};

ReportSummary summarize_report(const Report& report) {
    ReportSummary s;
    std::set<std::string> distinct_sets;
    for (const auto& t : report.cases) {
        if (t.status == "passed") ++s.passed;
        else if (t.status == "failed") ++s.failed;
        else if (t.status == "unsupported") ++s.unsupported;
        if (!t.engines.empty()) {
            distinct_sets.insert(join_strings(t.engines, ","));
            if (std::find(t.engines.begin(), t.engines.end(), "ast") == t.engines.end()) {
                ++s.without_ast;
            }
        }
    }
    s.engine_sets.assign(distinct_sets.begin(), distinct_sets.end());
    if (s.engine_sets.empty()) {
        s.engines_label = "none";
    } else if (s.engine_sets.size() == 1 && s.engine_sets[0] == "ast,mir,native" && s.unsupported == 0) {
        s.engines_label = "both";
    } else if (s.engine_sets.size() == 1) {
        s.engines_label = s.engine_sets[0];
    } else {
        s.engines_label = join_strings(s.engine_sets, ";");
    }
    return s;
}

void write_junit(const Report& report, const Options& opts) {
    if (!opts.junit) return;
    std::ofstream out(*opts.junit, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("cannot write JUnit report: " + *opts.junit);
    std::size_t failures = 0;
    std::size_t skipped = 0;
    double total_time = 0.0;
    for (const auto& t : report.cases) {
        if (t.failure) ++failures;
        if (t.status == "unsupported") ++skipped;
        total_time += t.duration_sec;
    }
    out << std::fixed << std::setprecision(6);
    out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        << "<testsuites>\n"
        << "  <testsuite name=\"" << xml_escape(opts.target) << "\" tests=\"" << report.cases.size()
        << "\" failures=\"" << failures << "\" errors=\"" << report.errors.size() << "\"";
    if (skipped > 0) out << " skipped=\"" << skipped << "\"";
    out << " time=\"" << total_time << "\">\n";
    for (const auto& t : report.cases) {
        out << "    <testcase classname=\"" << xml_escape(t.file) << "\" name=\"" << xml_escape(t.name)
            << "\" time=\"" << t.duration_sec << "\"";
        const bool has_props = t.test_id.has_value() || !t.verifies.empty();
        const bool is_unsupported = (t.status == "unsupported");
        if (!t.failure && !has_props && !is_unsupported) {
            out << "/>\n";
            continue;
        }
        out << ">\n";
        if (has_props) {
            out << "      <properties>\n";
            if (t.test_id) {
                out << "        <property name=\"test_id\" value=\"" << xml_escape(*t.test_id) << "\"/>\n";
            }
            if (!t.verifies.empty()) {
                std::string joined;
                for (const auto& v : t.verifies) {
                    if (!joined.empty()) joined += ',';
                    joined += v;
                }
                out << "        <property name=\"verifies\" value=\"" << xml_escape(joined) << "\"/>\n";
            }
            out << "      </properties>\n";
        }
        if (is_unsupported) {
            out << "      <skipped message=\"" << xml_escape(t.reason) << "\"/>\n";
        }
        if (t.failure) {
            out << "      <failure type=\"" << xml_escape(t.failure->code)
                << "\" message=\"" << xml_escape(t.failure->message) << "\">"
                << xml_escape(diagnostic_line(t.failure_file.empty() ? t.file : t.failure_file, *t.failure))
                << "</failure>\n";
        }
        out << "    </testcase>\n";
    }
    for (const auto& [file, d] : report.errors) {
        out << "    <testcase classname=\"" << xml_escape(file) << "\" name=\"&lt;load-error&gt;\" time=\"0.000000\">\n"
            << "      <error type=\"" << xml_escape(d.code) << "\" message=\"" << xml_escape(d.message) << "\">"
            << xml_escape(diagnostic_line(file, d)) << "</error>\n"
            << "    </testcase>\n";
    }
    out << "  </testsuite>\n</testsuites>\n";
}

void print_json(std::ostream& os, const Report& report,
                const std::function<std::string(const std::string&)>& format_path = {}) {
    auto fmt = [&](const std::string& p) -> std::string {
        return format_path ? format_path(p) : p;
    };
    const ReportSummary summary = summarize_report(report);
    os << "{\"salusTests\":1,\"engines\":" << json_quoted(summary.engines_label) << ",\"engine_sets\":[";
    for (std::size_t i = 0; i < summary.engine_sets.size(); ++i) {
        if (i) os << ',';
        os << json_quoted(summary.engine_sets[i]);
    }
    os << "],\"without_ast\":" << summary.without_ast << ",\"cases\":[";
    bool comma = false;
    for (const auto& t : report.cases) {
        if (comma) os << ',';
        comma = true;
        os << "{\"file\":" << json_quoted(fmt(t.file)) << ",\"name\":" << json_quoted(t.name) << ',';
        json_pos(os, t.pos);
        if (t.test_id) os << ",\"test_id\":" << json_quoted(*t.test_id);
        os << ",\"status\":" << json_quoted(t.status) << ",\"engines\":[";
        for (std::size_t i = 0; i < t.engines.size(); ++i) {
            if (i) os << ',';
            os << json_quoted(t.engines[i]);
        }
        os << ']';
        if (!t.reason.empty()) os << ",\"reason\":" << json_quoted(t.reason);
        if (!t.verifies.empty()) os << ",\"verifies\":" << editor::json_ids(t.verifies);
        if (t.failure) {
            os << ",\"failure\":{";
            if (t.failure_file.empty()) {
                json_issue(os, *t.failure);
            } else {
                // failure의 행·열은 사례의 file 안 위치다. 가져온 모듈에서 실패하면 행·열은 테스트 함수를
                // 가리키고 실제 위치는 origin에 둔다. 이 필드를 모르는 클라이언트도 다른 파일의 행을 쓰지 않는다.
                json_issue(os, {t.pos, t.failure->code, t.failure->message});
                os << ",\"origin\":{\"file\":" << json_quoted(fmt(t.failure_file)) << ',';
                json_pos(os, t.failure->pos);
                os << '}';
            }
            os << '}';
        }
        os << '}';
    }
    os << "],\"errors\":[";
    comma = false;
    for (const auto& [file, d] : report.errors) {
        if (comma) os << ',';
        comma = true;
        os << "{\"file\":" << json_quoted(fmt(file)) << ',';
        json_issue(os, d);
        os << '}';
    }
    os << "]}\n";
}

void print(const Report& report, const Options& opts) {
    write_junit(report, opts);
    if (opts.json) {
        print_json(std::cout, report);
    } else {
        const ReportSummary summary = summarize_report(report);
        for (const auto& t : report.cases) {
            std::cout << t.status;
            if (t.test_id) std::cout << " [" << *t.test_id << ']';
            std::cout << ' ' << t.name << " (" << t.file << ':' << t.pos.line << ')';
            if (!t.reason.empty()) std::cout << " [" << t.reason << ']';
            std::cout << '\n';
            if (t.failure) std::cerr << diagnostic_line(t.failure_file.empty() ? t.file : t.failure_file, *t.failure);
        }
        for (const auto& [file, d] : report.errors) std::cerr << diagnostic_line(file, d);
        if (!opts.list) {
            std::cout << summary.passed << " passed, " << summary.failed << " failed, ";
            if (summary.unsupported > 0) std::cout << summary.unsupported << " unsupported, ";
            std::cout << report.errors.size() << " errors\n";
        }
    }
}
std::string trim_trailing_slashes(std::string s) {
    while (s.size() > 1 && (s.back() == '/' || s.back() == '\\')) s.pop_back();
    return s;
}

bool is_case_dir(const std::filesystem::path& p) {
    const std::string name = p.filename().string();
    return name.size() > 5 && name.ends_with(".case") && !name.starts_with('.');
}

std::vector<TestTarget> discover_test_targets(const std::string& raw_target,
                                              const std::optional<std::string>& inherited_root) {
    namespace fs = std::filesystem;
    const fs::path target(trim_trailing_slashes(raw_target));
    std::error_code ec;
    if (!fs::is_directory(target, ec)) {
        const fs::path parent = target.parent_path();
        if (!inherited_root && !parent.empty() && is_case_dir(parent)) {
            return {{target.string(), parent.string(), parent.stem().string(), std::nullopt}};
        }
        return {{target.string(), inherited_root, target.stem().string(), std::nullopt}};
    }
    if (is_case_dir(target)) {
        const fs::path entry = target / "main.sal";
        if (!fs::is_regular_file(entry, ec) || fs::is_symlink(entry, ec)) {
            return {{target.string(), std::nullopt, target.stem().string(),
                     "case directory is missing main.sal: " + target.string()}};
        }
        return {{entry.string(), target.string(), target.stem().string(), std::nullopt}};
    }
    const std::optional<std::string> dir_root =
        inherited_root ? inherited_root : std::optional<std::string>(target.string());
    std::vector<TestTarget> found;
    for (auto it = fs::recursive_directory_iterator(target); it != fs::recursive_directory_iterator(); ++it) {
        const auto& path = it->path();
        if (it->is_symlink()) continue;
        if (it->is_directory()) {
            const std::string fname = path.filename().string();
            if (fname.starts_with('.') || fname == "node_modules") {
                it.disable_recursion_pending();
            } else if (is_case_dir(path)) {
                it.disable_recursion_pending();
                const fs::path entry = path / "main.sal";
                if (!fs::is_regular_file(entry, ec) || fs::is_symlink(entry, ec)) {
                    found.push_back({path.string(), std::nullopt, path.stem().string(),
                                     "case directory is missing main.sal: " + path.string()});
                } else {
                    found.push_back({entry.string(), path.string(), path.stem().string(), std::nullopt});
                }
            }
        } else if (it->is_regular_file() && path.extension() == ".sal") {
            found.push_back({path.string(), dir_root, path.stem().string(), std::nullopt});
        }
    }
    std::sort(found.begin(), found.end(), [](const TestTarget& a, const TestTarget& b) {
        return a.entry < b.entry;
    });
    return found;
}

// 발견한 테스트와 실제 실행 결과를 같은 보고서에 모은다. 필터를 적용한 뒤 남은 테스트가 없는 경우도 진단 대상으로 남긴다.
Report run_tests_core(const Options& opts, const char* driver, bool emit_stdout) {
    Report report;
    std::string input;
    std::set<std::string> matched;
    if (opts.input) {
        const auto bytes = read_file(*opts.input);
        if (!bytes) {
            report.errors.emplace_back(opts.target, Diagnostic{{}, "E_TEST_INPUT", "cannot read the test input file"});
            report.exit_code = 2;
            if (emit_stdout) print(report, opts);
            return report;
        }
        input = *bytes;
    }
    // 디렉터리를 검사 범위로 주면 그 디렉터리가 범위 안 모든 소스의 모듈 뿌리다. 파일 하나를 주면 그 파일의
    // 디렉터리이고, 프로젝트에서는 entry의 디렉터리다(opts.root).
    for (const auto& target : discover_test_targets(opts.target, opts.root)) {
        if (target.discovery_error) {
            report.errors.emplace_back(target.entry, Diagnostic{{}, "E_TEST_TOOL", *target.discovery_error});
            report.exit_code = 2;
            continue;
        }
        std::vector<modules::File> files;
        try { run_file(target, opts, input, driver, report, matched, files); }
        catch (mir::VerificationFailure& failure) {
            if (failure.sources.empty()) {
                for (const auto& f : files) failure.sources.push_back(f.path);
                if (failure.sources.empty()) failure.sources.push_back(target.entry);
            }
            throw;
        }
        catch (const Diagnostic& d) {
            report.errors.emplace_back(modules::path_of(files, d, target.entry), d);
            report.exit_code = std::max(1, report.exit_code);
        } catch (const std::exception& e) {
            report.errors.emplace_back(target.entry, Diagnostic{{}, "E_TEST_TOOL", e.what()});
            report.exit_code = 2;
        }
    }
    if (report.errors.empty()) {
        for (const auto& name : opts.filters) if (!matched.contains(name))
            report.errors.emplace_back(opts.target, Diagnostic{{}, "E_TEST_NONE", "test not found: " + name});
        if (opts.test_id && opts.filters.empty() && matched.empty())
            report.errors.emplace_back(opts.target, Diagnostic{{}, "E_TEST_NONE", "no selected test has test ID " + *opts.test_id});
        else if (opts.verifies && opts.filters.empty() && matched.empty())
            report.errors.emplace_back(opts.target, Diagnostic{{}, "E_TEST_NONE", "no selected test verifies " + *opts.verifies});
        else if (opts.filters.empty() && !opts.list && matched.empty())
            report.errors.emplace_back(opts.target, Diagnostic{{}, "E_TEST_NONE", "no #[test] functions found"});
        if (!report.errors.empty()) report.exit_code = 1;
    }
    if (!opts.list && report.exit_code == 0) {
        const ReportSummary summary = summarize_report(report);
        if (summary.passed == 0 && summary.unsupported > 0) report.exit_code = 1;
    }
    if (emit_stdout) print(report, opts);
    return report;
}

int run_tests(const Options& opts, const char* driver) {
    return run_tests_core(opts, driver, true).exit_code;
}
} // namespace

int project_tests(const std::string& target, const char* driver, const std::string& root) {
    Options opts;
    opts.target = target;
    opts.engines = "both";
    opts.root = root;
    return run_tests(opts, driver);
}

ProjectTestReport run_project_tests_report(const std::string& target, const char* driver, const std::string& root,
                                           bool emit_stdout,
                                           const std::function<std::string(const std::string&)>& format_path) {
    Options opts;
    opts.target = target;
    opts.engines = "both";
    opts.root = root;
    const Report report = run_tests_core(opts, driver, emit_stdout);
    const ReportSummary summary = summarize_report(report);

    ProjectTestReport out;
    out.exit_code = report.exit_code;
    out.engines = summary.engines_label;
    out.engine_sets = summary.engine_sets;
    out.total = report.cases.size();
    out.passed = summary.passed;
    out.failed = summary.failed;
    out.unsupported = summary.unsupported;
    out.without_ast = summary.without_ast;
    out.cases.reserve(report.cases.size());
    for (const auto& t : report.cases) {
        out.cases.push_back({
            t.name,
            t.file,
            t.pos.line,
            t.status,
            t.test_id,
            {t.verifies.begin(), t.verifies.end()},
            t.failure ? std::optional<std::string>(t.failure->code) : std::nullopt,
            t.failure ? std::optional<std::string>(t.failure->message) : std::nullopt,
            t.engines,
            t.reason.empty() ? std::nullopt : std::optional<std::string>(t.reason),
        });
    }
    out.error_list.reserve(report.errors.size());
    for (const auto& [file, d] : report.errors) {
        ++out.errors;
        out.error_list.push_back({file, d.pos.line, d.code, d.message});
    }
    std::ostringstream js;
    print_json(js, report, format_path);
    out.json = std::move(js).str();
    return out;
}

// target이 프로젝트의 entry이거나 checks(파일 또는 그 디렉터리 아래)인지 본다. 편집기의 findProject와 같은
// 소속 규칙이다. 작업 디렉터리는 심볼릭 링크를 푼 경로이고(macOS의 /var → /private/var) 편집기는 링크 경로를
// 줄 수 있으므로, 세 경로 모두 있는 부분까지 링크를 풀어 비교한다.
bool belongs(const project::Manifest& manifest, const std::string& target) {
    std::error_code ec;
    const auto real = [&ec](const std::filesystem::path& p) { return std::filesystem::weakly_canonical(p, ec); };
    const auto file = real(target), entry = real(manifest.entry), checks = real(manifest.checks);
    if (ec) return false;
    if (file == entry || file == checks) return true;
    const auto relative = file.lexically_relative(checks);
    return !relative.empty() && relative != "." && *relative.begin() != ".." && relative.is_relative();
}

int test_command(int argc, char** argv) {
    Options opts;
    try {
        opts = options(argc, argv);
        if (opts.project) {
            // 선택 실행은 고른 파일·이름만 실행하고 모듈 뿌리만 프로젝트에서 가져온다. 서로 다른 두 프로젝트나
            // 프로젝트에 속하지 않는 소스를 함께 주면 어느 뿌리가 맞는지 알 수 없으므로 거부한다.
            if (project::is_manifest(opts.target))
                throw std::runtime_error("--project cannot be combined with a .salproj target");
            const auto manifest = project::load(*opts.project);
            if (!belongs(manifest, opts.target))
                throw std::runtime_error("test target is neither the project entry nor inside its checks");
            opts.root = project::module_root(manifest);
        } else if (project::is_manifest(opts.target)) {
            const auto manifest = project::load(opts.target);
            opts.target = manifest.checks;
            opts.root = project::module_root(manifest);
        }
        return run_tests(opts, argv[0]);
    } catch (const project::LoadError& e) {
        Report report;
        report.errors.emplace_back(e.file, e.diagnostic);
        report.exit_code = e.status;
        print(report, opts);
        return e.status;
    } catch (const std::exception& e) {
        std::cerr << "salus test: " << e.what() << '\n';
        return 2;
    }
}
} // namespace salus::cli
