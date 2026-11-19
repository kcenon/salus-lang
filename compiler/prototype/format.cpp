#include "format.hpp"

#include <algorithm>

namespace salus::formatting {
namespace {

bool comment(Role role) { return role == Role::LineComment || role == Role::BlockComment; }

std::string_view spelling(std::string_view source, const Piece& p) {
    return source.substr(p.begin, p.end - p.begin);
}

void newline(std::string& output, std::string_view eol, std::string_view source, const Piece& prev) {
    // A CR belonging to a line comment must not become part of its new terminator.
    if (eol == "\n" && prev.role == Role::LineComment && source[prev.end - 1] == '\r') output += '\r';
    output += eol;
}

std::string_view gap(std::string_view source, const Pieces& pieces, std::size_t i) {
    const auto start = i == 0 ? 0 : pieces[i - 1].end;
    const auto end = i == pieces.size() ? source.size() : pieces[i].begin;
    return source.substr(start, end - start);
}

int breaks(std::string_view whitespace) {
    int lines = 0;
    for (std::size_t i = 0; i < whitespace.size() && lines < 2; ++i) {
        if (whitespace[i] == '\r') {
            if (i + 1 < whitespace.size() && whitespace[i + 1] == '\n') ++i;
            ++lines;
        } else if (whitespace[i] == '\n') ++lines;
    }
    return lines;
}

std::string_view line_ending(std::string_view source, const Pieces& pieces) {
    // A raw multiline string can use different newlines than the surrounding code.
    for (std::size_t i = 0; i <= pieces.size(); ++i) {
        const auto whitespace = gap(source, pieces, i);
        const auto lf = whitespace.find('\n');
        if (lf != whitespace.npos) return lf && whitespace[lf - 1] == '\r' ? "\r\n" : "\n";
    }
    return "\n";
}

void attach_comments(std::string_view source, Pieces& pieces) {
    // A section break goes before its documentation. An end-of-line comment stays
    // with the preceding statement. No comment text is modified.
    std::size_t leading = pieces.size();
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        auto& p = pieces[i];
        if (comment(p.role)) {
            if (leading == pieces.size() && (i == 0 || breaks(gap(source, pieces, i))))
                leading = i;
        } else {
            if (leading < i && p.before != Before::Inline) {
                pieces[leading].before = p.before;
                p.before = Before::Inline;
            }
            leading = pieces.size();
        }
    }
}

bool space(std::string_view source, const Pieces& pieces, std::size_t i) {
    const auto& prev = pieces[i - 1];
    const auto& cur = pieces[i];
    const auto a = spelling(source, prev), b = spelling(source, cur);
    if (comment(prev.role) || comment(cur.role)) return true;
    if (b == "." && a.front() >= '0' && a.front() <= '9' && i + 1 < pieces.size() &&
        (comment(pieces[i + 1].role) || breaks(gap(source, pieces, i + 1)))) return true;
    if (cur.role == Role::GenericOpen || cur.role == Role::GenericClose || cur.role == Role::BinderClose ||
        cur.role == Role::IndexOpen || cur.role == Role::Unit) return false;
    if (b == ")" || b == "]" || b == "," || b == ";" || b == ":" || b == "." || b == "::") return false;
    if (b == "(" && cur.role != Role::GroupOpen) return false;
    if (prev.role == Role::GenericOpen || prev.role == Role::Prefix ||
        a == "(" || a == "[" || a == "#[" || a == "." || a == "::" || a == "&" || a == "~") return false;
    if (prev.role == Role::PatternRange || cur.role == Role::PatternRange) return false;
    if (a == "|" && prev.role != Role::BinderClose && prev.role != Role::PatternOr) return false;
    return !(a == "{" && b == "}");
}

struct Frame {
    bool block;    // A statement block adds one level immediately.
    bool indents;  // A parenthesized/list expression adds one only if wrapped.
};

} // namespace

std::string format(std::string_view source, std::string_view indent) {
    auto pieces = parse_pieces(source);
    attach_comments(source, pieces);
    const auto eol = line_ending(source, pieces);
    std::string out;
    out.reserve(source.size());
    if (source.starts_with("\xEF\xBB\xBF")) out += "\xEF\xBB\xBF";
    std::vector<Frame> groups;
    int depth = 0;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        const auto& p = pieces[i];
        const auto raw = spelling(source, p);
        const bool close = raw == ")" || raw == "]" || raw == "}" || p.role == Role::GenericClose;
        if (close) {
            if (groups.back().indents) --depth;
            groups.pop_back();
        }
        if (i > 0) {
            const auto& prev = pieces[i - 1];
            int lines = std::max(breaks(gap(source, pieces, i)), static_cast<int>(p.before));
            if (prev.role == Role::LineComment || (p.role == Role::BlockClose && prev.role != Role::BlockOpen))
                lines = std::max(lines, 1);
            if (lines) {
                if (!close && !groups.empty() && !groups.back().block && !groups.back().indents) {
                    groups.back().indents = true;
                    ++depth;
                }
                newline(out, eol, source, prev);
                if (lines == 2) out += eol;
                for (int j = 0; j < depth; ++j) out += indent;
            } else if (space(source, pieces, i)) out += ' ';
        }
        out += raw;
        if (raw == "(" || raw == "[" || raw == "#[" || raw == "{" || p.role == Role::GenericOpen) {
            const bool block = p.role == Role::BlockOpen;
            groups.push_back({block, block});
            if (block) ++depth;
        }
    }
    newline(out, eol, source, pieces.back());
    return out;
}

} // namespace salus::formatting
