#pragma once

#include "format.hpp"
#include "syntax.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace salus::parse_detail {
constexpr const char* kSyntaxCode = "E_SYNTAX";
[[noreturn]] void syntax_error(Position pos, std::string message) {
    throw Diagnostic{pos, kSyntaxCode, std::move(message)};
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

bool is_ident_start(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool is_ident_char(char c) { return is_ident_start(c) || is_digit(c); }

bool is_hex_digit(char c) {
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

int hex_value(char c) {
    if (is_digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return c - 'A' + 10;
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// 현재 지원하는 키워드와 향후 문법을 위해 예약한 키워드를 함께 검사한다.
// 어느 쪽이든 프로그램의 식별자로 쓸 수 없다.
bool is_reserved(std::string_view word) {
    static constexpr std::string_view kReserved[] = {
        "module", "import", "fn",     "export", "let",    "var", "return", "as",
        "if",     "else",   "while",  "for",    "loop",   "match",  "mut",
        "true",   "false",  "struct", "enum",   "impl",   "pub",    "use",
        "const",  "constexpr", "static", "break",  "continue", "self", "Self",   "type",
        "where",  "in",     "trait",  "unsafe", "async",  "await",  "move",
        "ref",    "dyn",    "crate",  "super",  "extern",
    };
    for (std::string_view r : kReserved) {
        if (r == word) return true;
    }
    return false;
}

// 프로토타입의 이후 단계를 위해 예약된 기본 타입 철자이다.
bool is_unsupported_primitive(std::string_view word) {
    static constexpr std::string_view kNames[] = {
        "i128", "isize", "u128",
    };
    for (std::string_view n : kNames) {
        if (n == word) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// 렉서
// ---------------------------------------------------------------------------

enum class Tok { Ident, Number, String, Char, FormatStart, Punct, End };

struct Token {
    Tok kind = Tok::End;
    Position pos;
    std::string text;     // 식별자, 숫자 어휘소, 디코딩된 문자열 또는 구두점이다.
    bool spaced = false;  // 앞에 공백이나 주석이 있다.
};

// 포맷 문자열의 리터럴 구간 하나이며, 보간 구멍의 여는 중괄호나
// 닫는 따옴표에서 끝난다.
struct FormatPiece {
    std::string text;
    Position text_pos;
    bool hole = false;
};

class Lexer {
public:
    // 렉서는 원문을 가리키는 뷰를 보관한다. 마지막 토큰과 위치를 읽을 때까지 호출자가 소스 버퍼를 유지해야 한다.
    explicit Lexer(std::string_view source, std::uint32_t file = 0) : src_(source) {
        pos_.file = file; // 이후 모든 토큰 위치가 같은 소스 번호를 가진다.
        // 맨 처음에 오는 UTF-8 바이트 순서 표식을 허용한다.
        if (src_.size() >= 3 && static_cast<unsigned char>(src_[0]) == 0xEF &&
            static_cast<unsigned char>(src_[1]) == 0xBB &&
            static_cast<unsigned char>(src_[2]) == 0xBF) {
            index_ = 3;
        }
    }

    std::size_t token_begin() const { return token_begin_; }
    std::size_t offset() const { return index_; }
    // 가장 최근에 렉싱한 텍스트 바로 뒤의 소스 위치이다.
    Position position() const { return pos_; }

    // 가장 최근의 어휘 진단 이후 검사 모드가 어떻게 계속할 수 있는지 나타낸다.
    enum class Fault { None, Byte, Number, String, Char, Fatal };
    Fault fault() const { return fault_; }

    // 문제가 된 어휘소의 나머지를 건너뛰어 그 뒤의 렉싱이 엄격한 렉싱이 그 위치에서 만들어 낼
    // 결과와 정확히 같게 한다; 그런 지점이 없으면(종료되지 않은 텍스트) false이다.
    bool resume() {
        switch (std::exchange(fault_, Fault::None)) {
            case Fault::Byte:  // UTF-8 시퀀스 전체
                do bump(); while (!at_end() && (static_cast<unsigned char>(peek()) & 0xC0) == 0x80);
                return true;
            case Fault::Number:  // 예: 12abc 또는 1.2.3의 나머지
                while (!at_end() && (is_ident_char(peek()) || (peek() == '.' && is_digit(peek(1))))) bump();
                return true;
            case Fault::String:  // 이스케이프를 따르며 닫는 따옴표까지
                while (!at_end()) {
                    const char c = peek();
                    bump();
                    if (c == '"') return true;
                    if (c == '\\' && !at_end()) bump();
                }
                return false;
            case Fault::Char:
                // Character literals are single-line: stop at a newline or CR and resume on the next line
                // (return false only at EOF), whereas double-quoted strings may span lines until EOF.
                while (!at_end() && peek() != '\n' && peek() != '\r') {
                    const char c = peek();
                    bump();
                    if (c == '\'') return true;
                    if (c == '\\' && !at_end() && peek() != '\n' && peek() != '\r') bump();
                }
                return !at_end();
            default:
                return false;
        }
    }

    // 공백·주석을 건너뛴 뒤에도 앞 토큰과 붙어 있었는지 기록한다. 단위 표기와 서식 지정에서 이 경계가 필요하다.
    Token next(formatting::Pieces* pieces = nullptr, bool split_digits = false, bool allow_unit_quote = false) {
        Token token;
        fault_ = Fault::Fatal;  // 여기서는 종료되지 않은 블록 주석만 실패한다
        token.spaced = skip_trivia(pieces);
        fault_ = Fault::None;
        token_begin_ = index_;
        token.pos = pos_;
        if (at_end()) {
            token.kind = Tok::End;
            return token;
        }

        const char c = peek();
        if (is_ident_start(c)) {
            const std::size_t start = index_;
            while (!at_end() && is_ident_char(peek())) bump();
            token.text = std::string(src_.substr(start, index_ - start));
            if (token.text == "f" && !at_end() && peek() == '"') {
                bump();  // 여는 따옴표; 본문은 파서가 스캔한다.
                token.kind = Tok::FormatStart;
            } else {
                token.kind = Tok::Ident;
            }
            return token;
        }
        if (is_digit(c)) {
            token.kind = Tok::Number;
            if (split_digits) {
                do bump(); while (is_digit(peek()));
                token.text = std::string(src_.substr(token_begin_, index_ - token_begin_));
                return token;
            }
            fault_ = Fault::Number;
            token.text = lex_number();
            fault_ = Fault::None;
            return token;
        }
        if (c == '"') {
            token.kind = Tok::String;
            fault_ = Fault::String;
            token.text = lex_string(token.pos);
            fault_ = Fault::None;
            return token;
        }
        if (allow_unit_quote && c == '\'') {
            token.kind = Tok::Punct;
            token.text = "'";
            bump();
            return token;
        }
        if (!allow_unit_quote && c == '\'') {
            token.kind = Tok::Char;
            fault_ = Fault::Char;
            token.text = lex_char(token.pos);
            fault_ = Fault::None;
            return token;
        }

        token.kind = Tok::Punct;
        if (c == '.' && peek(1) == '.') {
            bump();
            bump();
            token.text = "..";
            if (peek() == '=') { bump(); token.text += '='; }
            return token;
        }
        if (c == '#' && peek(1) == '!' && peek(2) == '[') {
            token.text = "#![";
            bump();
            bump();
            bump();
            return token;
        }
        if ((c == ':' && peek(1) == ':') || ((c == '-' || c == '=') && peek(1) == '>') || (c == '#' && peek(1) == '[') ||
            (c == '?' && peek(1) == '.') || (c == '|' && peek(1) == '>') ||
            ((c == '&' || c == '|' || c == '?') && peek(1) == c) ||
            (peek(1) == '=' && std::string_view("=!<>+-*/%&|^").find(c) != std::string_view::npos)) {
            token.text = std::string(src_.substr(index_, 2));
            bump();
            bump();
            return token;
        }
        static constexpr std::string_view kSingle = "(){}[]<>,;:.+-*/&^%=!~|?";
        if (kSingle.find(c) != std::string_view::npos) {
            token.text = std::string(1, c);
            bump();
            return token;
        }

        fault_ = Fault::Byte;
        const auto uc = static_cast<unsigned char>(c);
        if (uc >= 0x80) {
            syntax_error(pos_, "non-ASCII character outside a string literal or comment; "
                               "only ASCII identifiers and operators are allowed");
        }
        if (uc < 0x20 || uc == 0x7F) {
            syntax_error(pos_, "unexpected control character in source; remove it");
        }
        syntax_error(pos_, std::string("unexpected character '") + c +
                               "'; it is not part of the supported Salus syntax");
    }

    // 포맷 문자열의 리터럴 텍스트를 다음 보간 구멍이나 닫는 따옴표까지
    // 스캔한다.  `format_pos`는 앞에 오는 `f`의 위치이다.
    FormatPiece scan_format_piece(Position format_pos) {
        FormatPiece piece;
        piece.text_pos = pos_;
        for (;;) {
            if (at_end()) {
                syntax_error(format_pos, "unterminated format string; add a closing '\"'");
            }
            const char c = peek();
            if (c == '"') {
                bump();
                piece.hole = false;
                return piece;
            }
            if (c == '{') {
                if (peek(1) == '{') {
                    bump();
                    bump();
                    piece.text += '{';
                    continue;
                }
                bump();
                piece.hole = true;
                return piece;
            }
            if (c == '}') {
                if (peek(1) == '}') {
                    bump();
                    bump();
                    piece.text += '}';
                    continue;
                }
                syntax_error(pos_, "unmatched '}' in format string; write '}}' for a literal brace");
            }
            if (c == '\\') {
                decode_escape(piece.text, format_pos);
                continue;
            }
            piece.text += c;
            bump();
        }
    }

    // 바로 다음 소스 문자가 `c`이면 그것을 소비한다(트리비아는 건너뛰지 않는다).
    bool take_char(char c) {
        if (!at_end() && peek() == c) {
            bump();
            return true;
        }
        return false;
    }

private:
    bool at_end(std::size_t ahead = 0) const { return index_ + ahead >= src_.size(); }

    char peek(std::size_t ahead = 0) const {
        return at_end(ahead) ? '\0' : src_[index_ + ahead];
    }

    void bump() {
        const auto c = static_cast<unsigned char>(src_[index_++]);
        if (c == '\n') {
            ++pos_.line;
            pos_.column = 1;
        } else if ((c & 0xC0) != 0x80) {
            // 진단의 열 번호는 유니코드 코드 포인트마다 한 칸씩 센다. UTF-8 후속 바이트는 건너뛴다.
            ++pos_.column;
        }
    }

    // 공백, `// line` 주석, 중첩된 `/* block */` 주석을 건너뛴다.
    bool skip_trivia(formatting::Pieces* pieces) {
        bool skipped = false;
        while (!at_end()) {
            const char c = peek();
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
                bump();
                skipped = true;
            } else if (c == '/' && peek(1) == '/') {
                const auto begin = index_;
                while (!at_end() && peek() != '\n') bump();
                if (pieces) {
                    const bool ends_in_cr = src_[index_ - 1] == '\r';
                    pieces->push_back({begin, index_ - ends_in_cr, formatting::Role::LineComment});
                }
                skipped = true;
            } else if (c == '/' && peek(1) == '*') {
                const auto begin = index_;
                const Position start = pos_;
                bump();
                bump();
                int depth = 1;
                while (depth > 0) {
                    if (at_end()) {
                        syntax_error(start, "unterminated block comment; close it with '*/'");
                    }
                    if (peek() == '/' && peek(1) == '*') {
                        bump();
                        bump();
                        ++depth;
                    } else if (peek() == '*' && peek(1) == '/') {
                        bump();
                        bump();
                        --depth;
                    } else {
                        bump();
                    }
                }
                if (pieces) pieces->push_back({begin, index_, formatting::Role::BlockComment});
                skipped = true;
            } else {
                break;
            }
        }
        return skipped;
    }

    std::string lex_radix_integer(std::size_t start) {
        const bool hex = peek(1) == 'x';
        const auto digit = [hex](char c) { return hex ? is_hex_digit(c) : c == '0' || c == '1'; };
        const std::string_view radix = hex ? "hexadecimal" : "binary";
        bump();
        bump();
        if (!digit(peek()))
            syntax_error(pos_, "malformed " + std::string(radix) + " literal: expected a " +
                               std::string(radix) + " digit after the prefix");
        do bump(); while (digit(peek()) || peek() == '_');
        if (is_ident_char(peek()))
            syntax_error(pos_, "malformed " + std::string(radix) + " literal: invalid digit or suffix");
        if (peek() == '.' && is_digit(peek(1)))
            syntax_error(pos_, "malformed " + std::string(radix) + " literal: a radix-prefixed integer has no fractional part");
        return std::string(src_.substr(start, index_ - start));
    }

    // DIGITS [ '.' DIGITS ] [ ('e'|'E') ['+'|'-'] DIGIT { DIGIT } ]
    std::string lex_number() {
        const std::size_t start = index_;
        if (peek() == '0' && (peek(1) == 'x' || peek(1) == 'b'))
            return lex_radix_integer(start);
        do bump(); while (is_digit(peek()) || peek() == '_');

        if (peek() == '.' && !at_end(1)) {
            if (is_digit(peek(1))) {
                bump();
                do bump(); while (is_digit(peek()) || peek() == '_');
            } else if (peek(1) != '.' && !is_ident_start(peek(1))) {
                bump();
                syntax_error(pos_, "malformed numeric literal: expected digits after the "
                                   "decimal point, e.g. 1.0");
            }
            // 그렇지 않으면 `1.name(...)`은 정수 철자에 대한 메서드 호출이 된다.
        } else if (peek() == '.' && at_end(1)) {
            bump();
            syntax_error(pos_, "malformed numeric literal: expected digits after the "
                               "decimal point, e.g. 1.0");
        }

        if (peek() == 'e' || peek() == 'E') {
            bump();
            if (peek() == '+' || peek() == '-') bump();
            if (at_end() || !is_digit(peek())) {
                syntax_error(pos_, "malformed numeric literal: the exponent needs digits, "
                                   "e.g. 1.5e3 or 2E-4");
            }
            while (!at_end() && is_digit(peek())) bump();
        }

        if (!at_end() && is_ident_char(peek())) {
            syntax_error(pos_, "malformed numeric literal: unexpected character after the "
                               "number (numeric suffixes and exponent separators are not "
                               "supported; attach units as 5.0[mg])");
        }
        if (peek() == '.' && is_digit(peek(1))) {
            syntax_error(pos_, "malformed numeric literal: a number may contain only one "
                               "decimal point");
        }
        return std::string(src_.substr(start, index_ - start));
    }

    std::string lex_char(Position literal_pos) {
        bump();  // 여는 작은따옴표
        if (at_end() || peek() == '\n' || peek() == '\r') {
            syntax_error(literal_pos, "unterminated character literal; add a closing '''");
        }
        if (peek() == '\'') {
            // Leave the closing quote for Fault::Char recovery so subsequent tokens on the line are preserved.
            syntax_error(literal_pos, "empty character literal; write a single Unicode scalar value such as 'a'");
        }
        std::string out;
        if (peek() == '\\') {
            decode_escape(out, literal_pos, '\'', "character");
        } else {
            const unsigned char lead = static_cast<unsigned char>(peek());
            if (lead < 0x20 || lead == 0x7F) {
                syntax_error(pos_, "unexpected control character in character literal; use an escape sequence");
            }
            if (lead < 0x80) {
                out += static_cast<char>(lead);
                bump();
            } else {
                std::size_t expected_len = 0;
                std::uint32_t cp = 0;
                std::uint32_t min_cp = 0;
                if ((lead & 0xE0) == 0xC0) { expected_len = 2; cp = lead & 0x1F; min_cp = 0x80; }
                else if ((lead & 0xF0) == 0xE0) { expected_len = 3; cp = lead & 0x0F; min_cp = 0x800; }
                else if ((lead & 0xF8) == 0xF0) { expected_len = 4; cp = lead & 0x07; min_cp = 0x10000; }
                else syntax_error(pos_, "invalid UTF-8 sequence in character literal");
                out += static_cast<char>(lead);
                bump();
                for (std::size_t i = 1; i < expected_len; ++i) {
                    if (at_end()) syntax_error(literal_pos, "invalid UTF-8 sequence in character literal");
                    const unsigned char cont = static_cast<unsigned char>(peek());
                    if ((cont & 0xC0) != 0x80) syntax_error(pos_, "invalid UTF-8 sequence in character literal");
                    cp = (cp << 6) | (cont & 0x3F);
                    out += static_cast<char>(cont);
                    bump();
                }
                if (cp < min_cp || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                    syntax_error(literal_pos, "invalid Unicode scalar value in character literal");
                }
            }
        }
        if (at_end() || peek() == '\n' || peek() == '\r') {
            syntax_error(literal_pos, "unterminated character literal; add a closing '''");
        }
        if (peek() != '\'') {
            syntax_error(literal_pos, "character literal must contain a single Unicode scalar value");
        }
        bump();  // 닫는 작은따옴표
        return out;
    }

    std::string lex_string(Position literal_pos) {
        std::string out;
        bump();  // 여는 따옴표
        for (;;) {
            if (at_end()) {
                syntax_error(literal_pos, "unterminated string literal; add a closing '\"'");
            }
            const char c = peek();
            if (c == '"') {
                bump();
                return out;
            }
            if (c == '\\') {
                decode_escape(out, literal_pos);
                continue;
            }
            out += c;
            bump();
        }
    }

    // 백슬래시에서 시작하는 이스케이프 시퀀스 하나를 디코딩한다.
    void decode_escape(std::string& out, Position literal_pos, char quote = '"',
                       std::string_view kind_name = "string") {
        const Position escape_pos = pos_;
        bump();  // 백슬래시
        if (at_end()) {
            syntax_error(literal_pos, std::string("unterminated ") + std::string(kind_name) +
                                      " literal; add a closing '" + std::string(1, quote) + "'");
        }
        const char c = peek();
        switch (c) {
            case 'n': out += '\n'; bump(); return;
            case 't': out += '\t'; bump(); return;
            case 'r': out += '\r'; bump(); return;
            case '0': out += '\0'; bump(); return;
            case '\\': out += '\\'; bump(); return;
            case '"': out += '"'; bump(); return;
            case '\'': out += '\''; bump(); return;
            case 'u': {
                bump();
                if (peek() != '{') {
                    syntax_error(escape_pos, "malformed unicode escape; write \\u{XXXX} with "
                                             "1 to 6 hex digits");
                }
                bump();
                std::uint32_t cp = 0;
                int digits = 0;
                while (!at_end() && is_hex_digit(peek())) {
                    if (++digits > 6) break;
                    cp = cp * 16 + static_cast<std::uint32_t>(hex_value(peek()));
                    bump();
                }
                if (digits == 0 || digits > 6 || peek() != '}') {
                    syntax_error(escape_pos, "malformed unicode escape; write \\u{XXXX} with "
                                             "1 to 6 hex digits");
                }
                bump();
                if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
                    syntax_error(escape_pos, "invalid unicode escape: not a Unicode scalar "
                                             "value; use a code point up to 10FFFF outside "
                                             "the surrogate range");
                }
                append_utf8(out, cp);
                return;
            }
            default:
                syntax_error(escape_pos, "unknown escape sequence; supported escapes are "
                                         "\\n \\t \\r \\0 \\\\ \\\" \\' and \\u{XXXX}");
        }
    }

    std::string_view src_;
    std::size_t index_ = 0;
    std::size_t token_begin_ = 0;
    Position pos_{1, 1};
    Fault fault_ = Fault::None;
};

struct Stop {};          // 검사 모드가 끝났다: 한도에 도달했거나 나머지를 렉싱할 수 없다.
struct ItemBoundary {};  // 깨진 문장이 다음 선언까지 이어졌다('}'가 빠졌다).

std::string describe(const Token& token) {
    switch (token.kind) {
        case Tok::End: return "end of input";
        case Tok::Ident:
            return is_reserved(token.text) ? "keyword '" + token.text + "'"
                                           : "identifier '" + token.text + "'";
        case Tok::Number: return "a numeric literal";
        case Tok::String: return "a string literal";
        case Tok::Char: return "a character literal";
        case Tok::FormatStart: return "a format string";
        case Tok::Punct: return "'" + token.text + "'";
    }
    return "unexpected input";
}


} // namespace salus::parse_detail
