#include "format.hpp"

#include <algorithm>
#include <utility>

namespace salus::formatting {
namespace {

bool comment(Role role) { return role == Role::LineComment || role == Role::BlockComment; }

std::string_view spelling(std::string_view source, const Piece& p) {
    return source.substr(p.begin, p.end - p.begin);
}

void newline(std::string& output, std::string_view eol, std::string_view source, const Piece& prev) {
    // 줄 주석에 속한 CR은 새 종결자의 일부가 되면 안 된다.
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

// 문자열 안의 개행과 소스의 줄바꿈을 구분해 CRLF 파일을 서식 지정할 때도 리터럴 값을 보존한다.
std::string_view line_ending(std::string_view source, const Pieces& pieces) {
    // 원시 여러 줄 문자열은 주변 코드와 다른 줄바꿈을 쓸 수 있다.
    for (std::size_t i = 0; i <= pieces.size(); ++i) {
        const auto whitespace = gap(source, pieces, i);
        const auto lf = whitespace.find('\n');
        if (lf != whitespace.npos) return lf && whitespace[lf - 1] == '\r' ? "\r\n" : "\n";
    }
    return "\n";
}

// 줄 끝 설명은 앞 문장에 붙이고 다음 선언의 설명은 선언과 함께 이동시켜 서식 변경 뒤에도 주석 대상을 유지한다.
void attach_comments(std::string_view source, Pieces& pieces) {
    // 구획 구분은 그 문서 앞에 온다. 줄 끝 주석은
    // 앞 문장에 붙어 있다. 주석 텍스트는 수정하지 않는다.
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
    if (prev.role == Role::BinaryBit || cur.role == Role::BinaryBit) return true;
    if (cur.role == Role::GenericOpen || cur.role == Role::GenericClose || cur.role == Role::BinderClose ||
        cur.role == Role::IndexOpen || cur.role == Role::Unit || cur.role == Role::OptionalTypeSuffix ||
        cur.role == Role::MacroBang) return false;
    if (a == "?" && (b == "?" || b == "." || b == "?.")) return true;
    if (b == ")" || b == "]" || b == "," || b == ";" || b == ":" || b == "." || b == "::" || b == "?" || b == "?.") return false;
    if (b == "(" && cur.role != Role::GroupOpen) return false;
    if (prev.role == Role::GenericOpen || prev.role == Role::Prefix || prev.role == Role::ShiftFirst ||
        a == "(" || a == "[" || a == "#[" || a == "#![" || a == "." || a == "?." || a == "::" || a == "&" || a == "~") return false;
    if (prev.role == Role::Range || cur.role == Role::Range) return false;
    if (a == "|" && prev.role != Role::BinderClose && prev.role != Role::PatternOr) return false;
    return !(a == "{" && b == "}");
}

bool delimited(SyntaxKind kind) {
    return kind != SyntaxKind::File && kind != SyntaxKind::Module &&
           kind != SyntaxKind::Import && kind != SyntaxKind::Declaration;
}

struct Frame {
    std::size_t end;
    bool block;    // 문장 블록은 즉시 한 단계를 추가한다.
    bool indents;  // 괄호/목록 표현식은 줄바꿈될 때만 한 단계를 추가한다.
};

} // namespace

// CST는 원문 전체를 덮지만 포매터는 공백 잎을 재배치한다. 원래 토큰 철자와 주석은
// 범위에서 다시 쓰고, BOM과 줄바꿈은 각각의 원문 규칙을 적용한다.
std::string format(std::string_view input, std::string_view indent) {
    auto syntax = parse_concrete(input);
    const std::string_view source = syntax.source;
    auto pieces = std::move(syntax.leaves);
    std::erase_if(pieces, [](const Piece& p) {
        return p.role == Role::Whitespace || p.role == Role::ByteOrderMark;
    });
    attach_comments(source, pieces);
    const auto eol = line_ending(source, pieces);
    std::string out;
    out.reserve(source.size());
    if (source.starts_with("\xEF\xBB\xBF")) out += "\xEF\xBB\xBF";
    std::vector<Frame> groups;
    auto node = syntax.nodes.begin();
    int depth = 0;
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        const auto& p = pieces[i];
        const auto raw = spelling(source, p);
        const bool close = !groups.empty() && groups.back().end == p.end;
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
                const int extra = p.role == Role::Contract ? 1 : 0;
                for (int j = 0; j < depth + extra; ++j) out += indent;
            } else if (space(source, pieces, i)) out += ' ';
        }
        out += raw;
        while (node != syntax.nodes.end() && !delimited(node->kind)) ++node;
        if (node != syntax.nodes.end() && node->begin == p.begin) {
            const bool block = node->kind == SyntaxKind::Block;
            groups.push_back({node->end, block, block});
            if (block) ++depth;
            ++node;
        }
    }
    newline(out, eol, source, pieces.back());
    return out;
}

} // namespace salus::formatting
