// Salus front end: lexer and recursive-descent parser.
//
// Grammar subset accepted (everything else is rejected with E_SYNTAX):
//
//   program    := 'module' dotted ';' { 'import' dotted ';' } decl { decl }
//   decl       := { function-attribute } [ 'export' ] [ 'async' ] function | [ 'export' ] structure
//               | [ 'export' ] enumeration
//   dotted     := ident { '.' ident }
//   function   := 'fn' ident '(' [ param { ',' param } [ ',' ] ] ')'
//                 [ '->' type ] { contract } block
//   structure  := 'struct' ident ';'                         (marker struct)
//               | 'struct' ident '{' { member } '}'
//   member     := [ 'export' ] ident ':' type ';'
//               | '~' ident '(' ')' block       (destructor; ident must be the
//                                                struct's own name; at most one)
//   enumeration := 'enum' ident '{' [ variant { ',' variant } [ ',' ] ] '}'
//                 (generic enums such as 'enum E<T>' are rejected)
//   variant    := ident                                          (unit variant)
//               | ident '(' [ type { ',' type } [ ',' ] ] ')'   (tuple variant)
//               | ident '{' [ ident ':' type { ',' ident ':' type } [ ',' ] ] '}'
//                                                                (record variant)
//   contract   := 'pre' '(' expr ')' | 'post' '(' [ ident ':' ] expr ')'
//                 ('pre' / 'post' are contextual: identifiers everywhere else)
//   param      := ident ':' type
//   block      := '{' { statement | ';' } [ tail ] '}'
//   statement  := binding ident [ ':' type ] '=' expr ';'
//               | binding let-pats [ ':' type ] '=' expr [ 'else' block ] ';'
//                 (any other pattern, or 'else', makes a LetElse; a let-else
//                  initializer may not end in an unparenthesised '}')
//               | 'return' [ expr ] ';'
//               | expr ';'
//               | ifexpr [ ';' ]            (standalone 'if' needs no ';')
//               | whileexpr [ ';' ]         (standalone 'while' needs no ';')
//               | forexpr [ ';' ]           (standalone 'for' needs no ';')
//               | blockexpr [ ';' ]         (standalone '{ ... }' needs no ';',
//                                            unless a postfix/operator follows)
//   binding    := 'let' | 'var'             ('var' applies to every name in the pattern)
//   tail       := expr                      (last item of a block, no ';')
//   type       := 'i32' | 'f64' [ unit ] | '&' 'str' | 'str' | 'String' | 'void' | 'bool'
//               | ident                     (user-defined struct or enum name)
//               | 'PatientId' | 'Point3' '<' frame [ ',' ] '>'
//               | 'Phi' '<' 'str' [ ',' ] '>'
//               | 'Affine' '<' frame ',' frame [ ',' ] '>'
//               | '[' type ';' length ']'      (fixed array; slices [T] rejected)
//               | 'Channel' '<' type [ ',' ] '>' (the engine accepts only Channel<i32>)
//               | 'Range' '<' type [ ',' ] '>'   (Range<i32>; bare Range can name a struct)
//   length     := decimal-digits               (range is checked by the engine)
//   frame      := 'Lps' | 'Ras'
//   expr       := assignment
//   assignment := range [ assignop assignment ]   (right-associative, yields void)
//   assignop   := '=' | '+=' | '-=' | '*=' | '/='
//   range      := disjunction [ ( '..' | '..=' ) disjunction ]
//                 (non-associative; both bounds are required, so '..b', 'a..' and
//                  'a..b..c' are rejected)
//   disjunction := conjunction { '||' conjunction }
//   conjunction := comparison { '&&' comparison }
//   comparison := additive [ cmpop additive ]   (non-associative)
//   cmpop      := '==' | '!=' | '<' | '>' | '<=' | '>='
//   additive   := multiplicative { ('+' | '-') multiplicative }
//   multiplicative := cast { ('*' | '/') cast }
//   cast       := unary { 'as' type }
//   unary      := '-' unary | '!' unary | postfix
//   postfix    := primary { '.' ident '(' args ')' | '.' ident | '.' 'await'
//                         | '[' expr ']' }
//                 ('.' ident followed by '(' is always a method call; otherwise
//                  it is a field access.  A '[' directly after a numeric
//                  literal is always its unit; a bare numeric literal cannot
//                  be indexed)
//   args       := [ expr { ',' expr } [ ',' ] ]
//   primary    := number [ unit ] | string | fstring | path [ '(' args ')' ]
//               | 'task' '::' 'scope' '(' 'async' '|' ident '|' block [ ',' ] ')'
//               | 'task' '::' 'timeout_at' '(' expr ',' 'async' '|' ident '|' block [ ',' ] ')'
//               | path '{' [ init { ',' init } [ ',' ] ] '}'    (struct literal, or a
//                                                 record variant when qualified)
//               | 'self' | 'true' | 'false' | ifexpr | matchexpr | blockexpr | '(' expr ')'
//               | whileexpr | forexpr | 'break' | 'continue'
//                 ('break' takes no value: a token that could begin one, except
//                  a '{' that opens the block after a cond, is rejected)
//               | '[' args ']' | '[' expr ';' length ']'
//   init       := ident ':' expr | ident    (shorthand: initialised by the
//                                            variable of the same name)
//   blockexpr  := block
//   ifexpr     := 'if' ( cond | 'let' let-pats '=' cond ) block [ 'else' ( block | ifexpr ) ]
//   whileexpr  := 'while' ( cond | 'let' let-pats '=' cond ) block
//   forexpr    := 'for' let-pats 'in' cond block
//   let-pats   := let-pat { '|' let-pat }   (no guards)
//   let-pat    := pattern | ident           (a bare name binds the whole value)
//   matchexpr  := 'match' cond '{' { pattern { '|' pattern } [ 'if' expr ] '=>' expr [ ',' ] } '}'
//   pattern    := '_' | 'true' | 'false' | string | signed-i32 [ ( '..' | '..=' ) signed-i32 ]
//               | ident '::' ident [ '(' [ binder { ',' binder } [ ',' ] ] ')' | record-pat ]
//   record-pat := '{' [ field-pat { ',' field-pat } [ ',' ] ] '}'
//               | '{' { field-pat ',' } '..' [ ',' ] '}'
//   field-pat  := ident [ ':' binder ]      (shorthand binds the field's own name)
//   binder     := ident | '_'               (nested patterns and literals are rejected)
//   cond       := expr, except that a struct literal may not appear in it
//                 outside parentheses, brackets, argument lists, blocks or
//                 other struct literals (so 'if flag { ... }' is a block and
//                 'match Shape::Empty { ... }' matches a unit variant value);
//                 qualified record variant literals follow the same rule
//   path       := ident { '::' ( ident | '<' frame [ ',' frame ] [ ',' ] '>' ) }
//                 (a qualified path that is not called names a unit variant;
//                  a path with generic arguments must be called)
//   unit       := '[' unit-token { unit-token } ']'
//   unit-token := ident | number | operator | '[' ident ']'
//                 (the last is a UCUM bracketed atom such as [degF], as in
//                  f64[[degF]] or 3[[degR]/h]; no whitespace or comments may
//                  appear inside it.  The checker validates the unit text.)
//
// A standalone ';' in a block is an empty statement and is simply skipped.
//
// Besides the recursion bound, the height of every expression tree is bounded
// while it is built (each node records its height), so long flat chains of
// left-associative operators, method calls or casts cannot produce an AST
// too deep for the recursive checker, evaluator or destructor.
//
// Diagnostics never quote string literal contents or raw source lines.

#include "syntax.hpp"
#include "i32.hpp"
#include "navigation.hpp"
#include "format.hpp"
#include "project.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace salus {
namespace {

constexpr const char* kSyntaxCode = "E_SYNTAX";

// Maximum nesting of expressions (parentheses, unary operators, calls,
// interpolations).  Keeps the recursive-descent parser well inside any
// reasonable stack size for adversarial input.
constexpr int kMaxNesting = 200;

// Maximum height of an expression tree (a leaf has height 1).  Bounds the
// recursion of every later pass over the AST, including flat operator,
// method and cast chains that the parser itself builds iteratively.  Wide
// argument and format lists do not add height.
constexpr int kMaxTreeHeight = 1000;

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

// Words that may not be used as identifiers: the keywords of the subset plus
// keywords of constructs the subset deliberately does not support.
bool is_reserved(std::string_view word) {
    static constexpr std::string_view kReserved[] = {
        "module", "import", "fn",     "export", "let",    "var", "return", "as",
        "if",     "else",   "while",  "for",    "loop",   "match",  "mut",
        "true",   "false",  "struct", "enum",   "impl",   "pub",    "use",
        "const",  "static", "break",  "continue", "self", "Self",   "type",
        "where",  "in",     "trait",  "unsafe", "async",  "await",  "move",
        "ref",    "dyn",    "crate",  "super",  "extern",
    };
    for (std::string_view r : kReserved) {
        if (r == word) return true;
    }
    return false;
}

// Primitive type spellings reserved for later stages of the prototype.
bool is_unsupported_primitive(std::string_view word) {
    static constexpr std::string_view kNames[] = {
        "i8", "i16", "i64", "i128", "isize", "u8", "u16", "u32",
        "u64", "u128", "usize", "f32", "char",
    };
    for (std::string_view n : kNames) {
        if (n == word) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Lexer
// ---------------------------------------------------------------------------

enum class Tok { Ident, Number, String, FormatStart, Punct, End };

struct Token {
    Tok kind = Tok::End;
    Position pos;
    std::string text;     // Identifier, numeric lexeme, decoded string or punctuation.
    bool spaced = false;  // Preceded by whitespace or a comment.
};

// One literal run of a format string, terminated either by the opening brace
// of an interpolation hole or by the closing quote.
struct FormatPiece {
    std::string text;
    Position text_pos;
    bool hole = false;
};

class Lexer {
public:
    explicit Lexer(std::string_view source) : src_(source) {
        // Tolerate a UTF-8 byte order mark at the very start.
        if (src_.size() >= 3 && static_cast<unsigned char>(src_[0]) == 0xEF &&
            static_cast<unsigned char>(src_[1]) == 0xBB &&
            static_cast<unsigned char>(src_[2]) == 0xBF) {
            index_ = 3;
        }
    }

    std::size_t token_begin() const { return token_begin_; }
    std::size_t offset() const { return index_; }
    // Source position just after the most recently lexed text.
    Position position() const { return pos_; }

    // How check mode may continue after the most recent lexical diagnostic.
    enum class Fault { None, Byte, Number, String, Fatal };
    Fault fault() const { return fault_; }

    // Skips the rest of the offending lexeme so that lexing after it is exactly what strict
    // lexing would produce there; false when no such point exists (unterminated text).
    bool resume() {
        switch (std::exchange(fault_, Fault::None)) {
            case Fault::Byte:  // the whole UTF-8 sequence
                do bump(); while (!at_end() && (static_cast<unsigned char>(peek()) & 0xC0) == 0x80);
                return true;
            case Fault::Number:  // e.g. the rest of 12abc or 1.2.3
                while (!at_end() && (is_ident_char(peek()) || (peek() == '.' && is_digit(peek(1))))) bump();
                return true;
            case Fault::String:  // through the closing quote, honouring escapes
                while (!at_end()) {
                    const char c = peek();
                    bump();
                    if (c == '"') return true;
                    if (c == '\\' && !at_end()) bump();
                }
                return false;
            default:
                return false;
        }
    }

    Token next(formatting::Pieces* pieces = nullptr) {
        Token token;
        fault_ = Fault::Fatal;  // only an unterminated block comment fails here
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
                bump();  // opening quote; the parser scans the body.
                token.kind = Tok::FormatStart;
            } else {
                token.kind = Tok::Ident;
            }
            return token;
        }
        if (is_digit(c)) {
            token.kind = Tok::Number;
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

        token.kind = Tok::Punct;
        if (c == '.' && peek(1) == '.') {
            bump();
            bump();
            token.text = "..";
            if (peek() == '=') { bump(); token.text += '='; }
            return token;
        }
        if ((c == ':' && peek(1) == ':') || ((c == '-' || c == '=') && peek(1) == '>') || (c == '#' && peek(1) == '[') ||
            ((c == '&' || c == '|') && peek(1) == c) ||
            (peek(1) == '=' && std::string_view("=!<>+-*/").find(c) != std::string_view::npos)) {
            token.text = std::string(src_.substr(index_, 2));
            bump();
            bump();
            return token;
        }
        static constexpr std::string_view kSingle = "(){}[]<>,;:.+-*/&^%=!~|";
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

    // Scans literal text of a format string up to the next interpolation hole
    // or the closing quote.  `format_pos` is the position of the leading `f`.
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

    // Consumes the very next source character (no trivia skipped) if it is `c`.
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
            // Columns count characters: UTF-8 continuation bytes do not advance.
            ++pos_.column;
        }
    }

    // Skips whitespace, `// line` comments and nested `/* block */` comments.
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

    // digits [ '.' digits ] [ ('e'|'E') ['+'|'-'] digits ]
    std::string lex_number() {
        const std::size_t start = index_;
        while (!at_end() && is_digit(peek())) bump();

        if (peek() == '.' && !at_end(1)) {
            if (is_digit(peek(1))) {
                bump();
                while (!at_end() && is_digit(peek())) bump();
            } else if (peek(1) != '.' && !is_ident_start(peek(1))) {
                bump();
                syntax_error(pos_, "malformed numeric literal: expected digits after the "
                                   "decimal point, e.g. 1.0");
            }
            // Otherwise `1.name(...)` is a method call on an integer spelling.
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
                               "number (digit separators, suffixes and hex literals are not "
                               "supported; attach units as 5.0[mg])");
        }
        if (peek() == '.' && is_digit(peek(1))) {
            syntax_error(pos_, "malformed numeric literal: a number may contain only one "
                               "decimal point");
        }
        return std::string(src_.substr(start, index_ - start));
    }

    std::string lex_string(Position literal_pos) {
        std::string out;
        bump();  // opening quote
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

    // Decodes one escape sequence starting at the backslash.
    void decode_escape(std::string& out, Position literal_pos) {
        const Position escape_pos = pos_;
        bump();  // backslash
        if (at_end()) {
            syntax_error(literal_pos, "unterminated string literal; add a closing '\"'");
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

struct Stop {};          // Check mode is done: the limit is reached or the rest cannot be lexed.
struct ItemBoundary {};  // A broken statement ran into the next declaration (a '}' is missing).

std::string describe(const Token& token) {
    switch (token.kind) {
        case Tok::End: return "end of input";
        case Tok::Ident:
            return is_reserved(token.text) ? "keyword '" + token.text + "'"
                                           : "identifier '" + token.text + "'";
        case Tok::Number: return "a numeric literal";
        case Tok::String: return "a string literal";
        case Tok::FormatStart: return "a format string";
        case Tok::Punct: return "'" + token.text + "'";
    }
    return "unexpected input";
}

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------

class Parser {
public:
    explicit Parser(std::string_view source, navigation::Syntax* locations = nullptr,
                    formatting::Pieces* pieces = nullptr)
        : lexer_(source), locations_(locations), pieces_(pieces) { advance(); }

    // Check mode; check_program lexes the first token so that it can be recovered from too.
    Parser(std::string_view source, std::vector<Diagnostic>& diagnostics, std::size_t limit)
        : lexer_(source), locations_(nullptr), pieces_(nullptr), diagnostics_(&diagnostics), limit_(limit) {}

    Expr single_expression() {
        Expr expr = parse_expression();
        if (cur_.kind != Tok::End) unexpected("end of expression");
        return expr;
    }

    Statement repl_cell() {
        std::vector<Statement> statements;
        parse_statement(statements, true);
        if (cur_.kind != Tok::End) unexpected("end of REPL cell");
        return std::move(statements.front());
    }

    void parse_program(Program& program) {
        if (locations_ && (is_word("import") || begins_item())) {
            // Offer a header only if the rest parses strictly. Keep incomplete files out of the index.
            auto& missing = locations_->missing_module;
            const Position first = cur_.pos;
            locations_ = nullptr;
            Program probe;
            parse_after_module(probe);
            missing = first;
            return;
        }
        parse_module(program);
        parse_after_module(program);
    }

    void parse_after_module(Program& program) {
        while (is_word("import")) parse_import(program);
        require_declaration();
        while (cur_.kind != Tok::End) {
            if (!locations_) { parse_item(program); continue; }
            const Lexer saved = lexer_;
            const Token first = cur_;
            const auto type_count = locations_->type_names.size();
            try { parse_item(program); }
            catch (const Diagnostic&) {
                locations_->type_names.resize(type_count);
                locations_->names.erase(locations_->names.lower_bound(first.pos), locations_->names.end());
                locations_->declarations.erase(locations_->declarations.lower_bound(first.pos), locations_->declarations.end());
                lexer_ = saved;
                cur_ = first;
                skip_broken_item();
            }
        }
    }

    // Check mode: parse_program, resuming after broken imports, declarations and statements.
    void check_program(Program& program) {
        try { advance(); } catch (const Diagnostic& d) { report(d); }
        checked_header([&] { parse_module(program); });
        while (is_word("import")) checked_header([&] { parse_import(program); });
        try { require_declaration(); } catch (const Diagnostic& d) { report(d); }
        while (cur_.kind != Tok::End) {
            const Lexer saved = lexer_;
            const Token first = cur_;
            item_column_ = first.pos.column;
            groups_.clear();
            braces_ = 0;
            try { parse_item(program); }
            catch (const ItemBoundary&) { /* cur_ begins the next declaration */ }
            catch (const Diagnostic& d) {
                report(d);
                skip_item(saved, first);
            }
        }
    }

private:
    void parse_module(Program& program) {
        if (!is_word("module")) {
            syntax_error(cur_.pos, "a Salus source file must begin with 'module <name>;', "
                                   "e.g. module clinic.dosing;");
        }
        advance();
        program.module_name = parse_dotted_name("module name");
        expect_punct(";", "after the module declaration");
    }

    void parse_import(Program& program) {
        start_line(formatting::Before::Line);
        advance();
        program.imports.push_back(parse_dotted_name("import name"));
        expect_punct(";", "after the import");
    }

    void require_declaration() const {
        if (cur_.kind == Tok::End) {
            syntax_error(cur_.pos, "expected at least one function declaration "
                                   "('fn name() { ... }')");
        }
    }
    std::string attribute_id() {
        if (cur_.kind != Tok::String) unexpected("a quoted trace ID");
        if (!valid_trace_id(cur_.text))
            syntax_error(cur_.pos, "trace IDs must start with an ASCII letter or digit and contain only letters, digits, '-', '_' or '.'");
        std::string id = std::move(cur_.text);
        advance();
        return id;
    }

    void function_attribute(Function& fn) {
        advance(); // '#['
        const Position pos = cur_.pos;
        if (is_word("test")) {
            if (fn.is_test) syntax_error(pos, "duplicate #[test]");
            fn.is_test = true;
            advance();
        } else {
            if (!is_word("req") && !is_word("risk_control") && !is_word("verifies"))
                unexpected("a function attribute: test, req, risk_control or verifies");
            const std::string kind = cur_.text;
            advance();
            expect_punct("(", "after the trace attribute");
            if (kind == "verifies") {
                for (;;) {
                    const Position id_pos = cur_.pos;
                    if (!fn.trace.verifies.insert(attribute_id()).second)
                        syntax_error(id_pos, "duplicate verification ID on this test");
                    if (!is_punct(",")) break;
                    advance();
                }
            } else {
                const Position id_pos = cur_.pos;
                std::string id = attribute_id();
                if (fn.trace.requirements.contains(id) || fn.trace.controls.contains(id))
                    syntax_error(id_pos, "duplicate implementation ID on this function");
                if (kind == "req") fn.trace.requirements.insert(std::move(id));
                else {
                    expect_punct(",", "before the hazard binding");
                    if (!is_word("hazard")) unexpected("'hazard' in #[risk_control]");
                    advance();
                    expect_punct("=", "after 'hazard'");
                    fn.trace.controls.emplace(std::move(id), attribute_id());
                }
            }
            expect_punct(")", "after trace arguments");
        }
        expect_punct("]", "to close the function attribute");
        start_line(formatting::Before::Line);
    }

    void parse_item(Program& program) {
        start_line(formatting::Before::Section);
        const Position start = cur_.pos;
        Function function;
        const bool annotated = is_punct("#[");
        while (is_punct("#[")) function_attribute(function);
        if (!function.is_test && !function.trace.verifies.empty())
            syntax_error(start, "#[verifies] requires #[test] on the same function");
        if (function.is_test && (!function.trace.requirements.empty() || !function.trace.controls.empty()))
            syntax_error(start, "put #[req] and #[risk_control] on an implementation function");
        const bool exported = is_word("export");
        if (exported) advance();
        const bool async = is_word("async");
        if (async) {
            advance();
            if (!is_word("fn")) unexpected("'fn' after 'async' (only functions can be async)");
        }
        if (is_word("fn")) {
            function.is_async = async;
            function.exported = exported;
            parse_function(start, function);
            program.functions.push_back(std::move(function));
        } else if (annotated) {
            unexpected("a function declaration after the attribute");
        } else if (is_word("struct")) {
            program.structures.push_back(parse_structure(start));
            program.structures.back().exported = exported;
        } else if (is_word("enum")) {
            program.structures.push_back(parse_enum(start));
            program.structures.back().exported = exported;
        } else {
            unexpected("'fn', 'struct' or 'enum' to begin a declaration");
        }
    }

    bool begins_item() const {
        return is_punct("#[") || is_word("fn") || is_word("struct") || is_word("enum") ||
               is_word("export") || is_word("async");
    }

    void skip_document_token() {
        if (cur_.kind != Tok::FormatStart) { advance(); return; }
        // Skip interpolation without indexing identifiers that appear inside it.
        Parser skip = *this;
        skip.locations_ = nullptr;
        skip.parse_format();
        lexer_ = skip.lexer_;
        cur_ = std::move(skip.cur_);
    }

    // Restart from a known lexical boundary. Consume the entire attribute stack
    // so a broken declaration cannot reappear with only its last attribute.
    void skip_broken_item() {
        const Position start = cur_.pos;
        while (is_punct("#[")) {
            advance();
            while (cur_.kind != Tok::End && !begins_item() && !is_punct("]")) skip_document_token();
            if (!is_punct("]")) return;
            advance();
        }
        if (is_word("export")) advance();
        if (is_word("async")) advance();
        if (is_word("fn") || is_word("struct") || is_word("enum")) advance();
        int braces = 0;
        while (cur_.kind != Tok::End) {
            if (braces == 0 && cur_.pos != start && begins_item()) return;
            if (is_punct("{")) ++braces;
            else if (is_punct("}") && braces > 0) --braces;
            skip_document_token();
        }
    }

    // ----- check-mode recovery ---------------------------------------------
    //
    // Recovery points are the statements of every block, each declaration, and the module
    // and import declarations.  advance() keeps the delimiters consumed and still open in
    // groups_, so a resynchronisation knows which groups the broken construct left open.
    // Skipped text is never reported again except for an unrecoverable lexical error, and
    // nothing after an error inside a format literal (the lexer is inside it) is checked.

    struct Nesting { std::size_t groups, braces; };
    Nesting nesting() const { return {groups_.size(), braces_}; }

    void track_group() {
        if (cur_.kind != Tok::Punct) return;
        const std::string& p = cur_.text;
        if (p == "(" || p == "[" || p == "#[" || p == "{") {
            groups_ += p.back();
            if (p == "{") ++braces_;
        } else if (p == "}") {  // also closes groups left open inside the braces
            if (braces_ == 0) return;
            groups_.resize(groups_.rfind('{'));
            --braces_;
        } else if ((p == ")" || p == "]") && !groups_.empty() && groups_.back() == (p == ")" ? '(' : '[')) {
            groups_.pop_back();
        }
    }

    // Keeps one diagnostic per position, in source order, and stops at the limit.
    void record(const Diagnostic& d) {
        if (diagnostics_->empty() || diagnostics_->back().pos < d.pos) diagnostics_->push_back(d);
        if (diagnostics_->size() >= limit_ || lost_) throw Stop{};
    }

    void report(const Diagnostic& d) {
        record(d);
        if (lexer_.fault() != Lexer::Fault::None) {  // d is lexical: move past the bad text
            if (!lexer_.resume()) throw Stop{};
            skip_advance();
        }
        if (cur_.kind == Tok::End) throw Stop{};  // further errors would only be about the end
    }

    void skip_advance() {
        for (;;) {
            try { advance(); return; }
            catch (const Diagnostic& d) {
                if (lexer_.resume()) continue;
                record(d);
                throw Stop{};
            }
        }
    }

    // A format literal, interpolations included, is skipped as one token.
    void skip_token() {
        if (cur_.kind == Tok::FormatStart) {
            try { checked_format_literal(); }
            catch (const Diagnostic& d) { record(d); }  // lost_ is set: this stops
            cur_.kind = Tok::FormatStart;  // not a stale interpolation '}'
        }
        skip_advance();
    }

    // A declaration keyword starting a line no further right than the declaration being
    // recovered most likely begins the next one after a missing '}'.
    bool at_item_boundary() const {
        if (!begins_item() || cur_.pos.column > item_column_ || cur_.pos.line <= last_end_.line)
            return false;
        if (!is_word("async")) return true;
        // An async closure can continue a task call after a line break.
        Lexer lookahead = lexer_;
        try {
            const Token next = lookahead.next();
            return next.kind == Tok::Ident && next.text == "fn";
        } catch (const Diagnostic&) { return false; }
    }

    // `inside` is the nesting just after the opening brace of the block being recovered.
    void recover_statement(const Diagnostic& d, Nesting inside) {
        const bool at_token = d.pos == cur_.pos;
        report(d);
        // A statement that ended at a line break without its ';' leaves the next one intact.
        if (at_token && groups_.size() == inside.groups && cur_.pos.line > last_end_.line &&
            cur_.pos != resumed_) {
            resumed_ = cur_.pos;
        } else {
            sync_statement(d, inside);
        }
        if (at_item_boundary()) throw ItemBoundary{};
    }

    // Skips through the ';' ending a broken statement, or up to a word that only begins a
    // statement, the block's '}' or the next declaration.  A ')' or ']' closing the group
    // around the block means the block lacks its '}': the enclosing statement recovers.
    void sync_statement(const Diagnostic& d, Nesting inside) {
        bool condition = false;  // 'let' after 'if' or 'while' belongs to the condition
        for (;;) {
            if (cur_.kind == Tok::End) throw Stop{};
            if (at_item_boundary()) break;
            if (braces_ == inside.braces) {
                const bool own = groups_.size() > inside.groups;
                if (is_punct("}")) break;
                if (is_punct(";") && (!own || groups_.back() != '[')) { skip_advance(); break; }
                if ((is_word("let") && !condition) || is_word("var") || is_word("return")) break;
                if (!own && inside.groups >= 2 && (is_punct(")") || is_punct("]")) &&
                    groups_[inside.groups - 2] == (is_punct(")") ? '(' : '[')) {
                    groups_.resize(inside.groups - 1);
                    braces_ = inside.braces - 1;
                    throw d;
                }
            }
            condition = is_word("if") || is_word("while");
            skip_token();
        }
        groups_.resize(inside.groups);
        braces_ = inside.braces;
    }

    // Like skip_broken_item, restarting at the declaration's first token, but also stopping
    // at a declaration that a missing '}' left inside it.
    void skip_item(const Lexer& saved, const Token& first) {
        lexer_ = saved;
        cur_ = first;
        groups_.clear();
        braces_ = 0;
        while (is_punct("#[")) {  // the whole attribute stack belongs to the broken item
            skip_advance();
            while (cur_.kind != Tok::End && !begins_item() && !is_punct("]")) skip_token();
            if (!is_punct("]")) return;
            skip_advance();
        }
        if (is_word("export")) skip_advance();
        if (is_word("async")) skip_advance();
        if (is_word("fn") || is_word("struct") || is_word("enum")) skip_advance();
        while (cur_.kind != Tok::End && !(groups_.empty() ? begins_item() : at_item_boundary()))
            skip_token();
    }

    // A broken module or import declaration ends at its ';' or the next import or item.
    template <class Step> void checked_header(Step step) {
        try { step(); }
        catch (const Diagnostic& d) {
            report(d);
            while (!is_punct(";") && !is_word("import") && !begins_item()) {
                if (cur_.kind == Tok::End) throw Stop{};
                skip_token();
            }
            if (is_punct(";")) skip_advance();
        }
    }

    // Saves, sets and restores whether a struct literal `Name { ... }` may
    // start at the current nesting level.  Only the unparenthesised head of an
    // 'if', 'match', 'while' or 'for' forbids them; every delimited sub-expression
    // re-allows them.
    class LiteralScope {
    public:
        LiteralScope(Parser& parser, bool allow, std::optional<Position>* record = nullptr)
            : parser_(parser), saved_(parser.allow_struct_literal_), previous_(parser.head_literal_) {
            parser_.allow_struct_literal_ = allow;
            parser_.head_literal_ = record;
        }
        ~LiteralScope() { parser_.allow_struct_literal_ = saved_; parser_.head_literal_ = previous_; }
        LiteralScope(const LiteralScope&) = delete;
        LiteralScope& operator=(const LiteralScope&) = delete;

    private:
        Parser& parser_;
        bool saved_;
        std::optional<Position>* previous_;
    };

    // RAII nesting counter for recursive expression productions.
    class DepthGuard {
    public:
        DepthGuard(Parser& parser, Position pos) : parser_(parser) {
            if (++parser_.depth_ > kMaxNesting) {
                --parser_.depth_;
                syntax_error(pos, "expression nesting is too deep; split it into smaller "
                                  "'let' bindings");
            }
        }
        ~DepthGuard() { --parser_.depth_; }
        DepthGuard(const DepthGuard&) = delete;
        DepthGuard& operator=(const DepthGuard&) = delete;

    private:
        Parser& parser_;
    };

    // ----- token helpers ---------------------------------------------------

    void advance() {
        last_closed_brace_ = is_punct("}");
        last_end_ = lexer_.position();  // end of the token being consumed
        if (diagnostics_) {
            Token next = lexer_.next();  // on a lexical error the consumed token stays current
            track_group();
            cur_ = std::move(next);
            return;
        }
        if (!locations_) {
            cur_ = lexer_.next(pieces_);
            if (pieces_ && cur_.kind != Tok::End)
                pieces_->push_back({lexer_.token_begin(), lexer_.offset(),
                    cur_.kind == Tok::String ? formatting::Role::String : formatting::Role::Ordinary});
            return;
        }
        try { cur_ = lexer_.next(); }
        catch (const Diagnostic& d) {
            // Preserve complete declarations when lookahead reaches unfinished input.
            cur_ = Token{Tok::End, d.pos, {}, false};
        }
    }

    void mark(formatting::Role role) {
        if (pieces_ && cur_.kind != Tok::End) pieces_->back().role = role;
    }

    void start_line(formatting::Before before) {
        if (pieces_ && cur_.kind != Tok::End) pieces_->back().before = before;
    }

    // Keep complete literal spelling, including escapes, interpolation and UCUM trivia.
    void finish_raw(std::size_t count, formatting::Role role) {
        if (!pieces_) return;
        pieces_->resize(count);
        pieces_->back().end = lexer_.offset();
        pieces_->back().role = role;
    }

    Position after_punctuation() const { return {cur_.pos.line, cur_.pos.column + 1}; }

    void extent(Position key, Position start, Position end) {
        if (locations_) locations_->declarations.emplace(key, navigation::Span{start, end});
    }

    void name_at(Position key) {
        if (locations_) locations_->names.emplace(key, cur_.pos);
    }

    bool is_punct(std::string_view p) const {
        return cur_.kind == Tok::Punct && cur_.text == p;
    }

    bool is_word(std::string_view w) const {
        return cur_.kind == Tok::Ident && cur_.text == w;
    }

    [[noreturn]] void unexpected(std::string_view expected) const {
        syntax_error(cur_.pos,
                     "expected " + std::string(expected) + ", found " + describe(cur_));
    }

    void expect_punct(std::string_view p, std::string_view context) {
        if (!is_punct(p)) {
            unexpected("'" + std::string(p) + "' " + std::string(context));
        }
        if (p == "<") mark(formatting::Role::GenericOpen);
        advance();
    }

    // Consumes a non-reserved identifier.
    std::string expect_name(std::string_view what) {
        if (cur_.kind != Tok::Ident) unexpected(what);
        if (is_reserved(cur_.text)) {
            syntax_error(cur_.pos, "'" + cur_.text + "' is a reserved keyword and cannot be "
                                   "used as " + std::string(what) + "; choose another name");
        }
        std::string name = cur_.text;
        advance();
        return name;
    }

    std::string expect_frame() {
        if (cur_.kind == Tok::Ident && (cur_.text == "Lps" || cur_.text == "Ras")) {
            std::string frame = cur_.text;
            advance();
            return frame;
        }
        unexpected("coordinate frame 'Lps' or 'Ras'");
    }

    // Consumes the optional trailing ',' of a non-empty generic list; the
    // caller then requires the closing '>'.
    void skip_trailing_comma() {
        if (is_punct(",")) advance();
    }

    // Requires the '>' closing a generic list.  A '>=' token here is split
    // into '>' and a following '=' (or '==' when another '=' is adjacent), so
    // `let p: Phi<str>=x;` keeps working now that '>=' is a single token.
    void expect_close_angle(std::string_view context) {
        mark(formatting::Role::GenericClose);
        if (is_punct(">")) {
            advance();
            return;
        }
        if (is_punct(">=")) {
            Token rest;
            rest.kind = Tok::Punct;
            rest.pos = cur_.pos;
            rest.pos.column += 1;
            rest.spaced = false;
            rest.text = lexer_.take_char('=') ? "==" : "=";
            last_closed_brace_ = false;  // the consumed half is '>'
            if (pieces_) {
                const auto split = pieces_->back().begin + 1;
                pieces_->back().end = split;
                pieces_->push_back({split, lexer_.offset()});
            }
            cur_ = std::move(rest);
            return;
        }
        unexpected("'>' " + std::string(context));
    }

    std::string parse_dotted_name(std::string_view what) {
        std::string name = expect_name(what);
        while (is_punct(".")) {
            advance();
            name += "." + expect_name(what);
        }
        return name;
    }

    // ----- declarations ----------------------------------------------------

    // Parses `struct Name;` or `struct Name { members }`.  The current token
    // is the 'struct' keyword (any 'export' has been consumed).
    Structure parse_structure(Position start) {
        advance();  // 'struct'
        Structure structure;
        structure.pos = cur_.pos;
        if (cur_.kind == Tok::Ident && is_unsupported_primitive(cur_.text)) {
            syntax_error(cur_.pos, "'" + cur_.text + "' names a primitive type "
                                   "and cannot be used as a struct name; choose another name");
        }
        structure.name = expect_name("a struct name");
        if (is_punct("<")) {
            syntax_error(cur_.pos, "generic structs are not supported in this prototype");
        }
        if (is_punct(";")) {  // marker struct
            extent(structure.pos, start, after_punctuation());
            advance();
            return structure;
        }
        if (is_punct("(")) {
            syntax_error(cur_.pos, "tuple structs are not supported; declare named fields "
                                   "as 'struct " + structure.name + " { name: T; }'");
        }
        mark(formatting::Role::BlockOpen);
        expect_punct("{", "to open the struct body, or ';' for a marker struct");

        while (!is_punct("}")) {
            if (cur_.kind == Tok::End) {
                unexpected("'}' to close struct '" + structure.name + "'");
            }
            start_line(formatting::Before::Line);
            const bool exported = is_word("export");
            if (exported) advance();
            if (is_punct("~")) {
                parse_destructor(structure);
                structure.destructor->exported = exported;
                continue;
            }
            if (is_word("fn")) {
                syntax_error(cur_.pos, "methods inside a struct are not supported in this "
                                       "prototype; declare a top-level function instead");
            }
            Parameter field;
            field.exported = exported;
            field.pos = cur_.pos;
            field.name = expect_name("a field name");
            expect_punct(":", "after the field name, followed by the field type");
            field.type = parse_type();
            if (is_punct("=")) {
                syntax_error(cur_.pos, "default field values are not supported; initialise "
                                       "every field in the struct literal");
            }
            extent(field.pos, field.pos, after_punctuation());
            expect_punct(";", "after the field declaration");
            structure.fields.push_back(std::move(field));
        }
        mark(formatting::Role::BlockClose);
        extent(structure.pos, start, after_punctuation());
        advance();  // '}'
        return structure;
    }

    // Parses `enum Name { variants }`.  The current token is the 'enum'
    // keyword (any 'export' has been consumed).  Variant and field names are
    // not checked for duplicates here; the checker owns those rules.
    Structure parse_enum(Position start) {
        advance();  // 'enum'
        Structure enumeration;
        enumeration.pos = cur_.pos;
        if (cur_.kind == Tok::Ident && is_unsupported_primitive(cur_.text)) {
            syntax_error(cur_.pos, "'" + cur_.text + "' names a primitive type "
                                   "and cannot be used as an enum name; choose another name");
        }
        enumeration.name = expect_name("an enum name");
        if (is_punct("<")) {
            syntax_error(cur_.pos, "generic enums are not supported in this prototype; "
                                   "declare the payload types concretely");
        }
        mark(formatting::Role::BlockOpen);
        expect_punct("{", "to open the enum body");

        std::vector<EnumVariant> variants;
        while (!is_punct("}")) {
            if (cur_.kind == Tok::End) {
                unexpected("'}' to close enum '" + enumeration.name + "'");
            }
            start_line(formatting::Before::Line);
            variants.push_back(parse_variant());
            if (is_punct(",")) {
                advance();
                continue;
            }
            if (!is_punct("}")) unexpected("',' or '}' after the enum variant");
        }
        mark(formatting::Role::BlockClose);
        extent(enumeration.pos, start, after_punctuation());
        advance();  // '}'
        enumeration.variants = std::move(variants);
        return enumeration;
    }

    // Parses one `Name`, `Name(T, ...)` or `Name { field: T, ... }` variant.
    // Tuple slots are parameters with an empty name positioned at their type.
    EnumVariant parse_variant() {
        EnumVariant variant;
        variant.name.pos = cur_.pos;
        variant.name.name = expect_name("an enum variant name");
        if (is_punct("(")) {
            variant.form = VariantForm::Tuple;
            advance();  // '('
            while (!is_punct(")")) {
                Parameter slot;
                slot.pos = cur_.pos;
                slot.type = parse_type();
                variant.fields.push_back(std::move(slot));
                if (is_punct(",")) {
                    advance();
                    continue;
                }
                if (!is_punct(")")) unexpected("',' or ')' in the tuple variant payload");
            }
            advance();  // ')'
        } else if (is_punct("{")) {
            variant.form = VariantForm::Record;
            advance();  // '{'
            while (!is_punct("}")) {
                if (cur_.kind == Tok::End) {
                    unexpected("'}' to close record variant '" + variant.name.name + "'");
                }
                Parameter field;
                field.pos = cur_.pos;
                field.name = expect_name("a field name in the record variant");
                expect_punct(":", "after the field name, followed by the field type");
                field.type = parse_type();
                extent(field.pos, field.pos, last_end_);
                variant.fields.push_back(std::move(field));
                if (is_punct(",")) {
                    advance();
                    continue;
                }
                if (!is_punct("}")) unexpected("',' or '}' in the record variant payload");
            }
            advance();  // '}'
        }
        extent(variant.name.pos, variant.name.pos, last_end_);
        return variant;
    }

    // Parses `~Name() { ... }` inside struct `structure`.  The current token
    // is '~'.
    void parse_destructor(Structure& structure) {
        const Position pos = cur_.pos;
        if (structure.destructor) {
            syntax_error(pos, "struct '" + structure.name + "' already has a destructor; a "
                              "struct may declare at most one '~" + structure.name + "()'");
        }
        advance();  // '~'
        name_at(pos);
        if (cur_.kind != Tok::Ident) unexpected("the struct name after '~'");
        if (cur_.text != structure.name) {
            syntax_error(cur_.pos, "destructor '~" + cur_.text + "' does not match struct '" +
                                       structure.name + "'; write '~" + structure.name +
                                       "()'");
        }
        advance();
        expect_punct("(", "after the destructor name");
        if (!is_punct(")")) {
            syntax_error(cur_.pos, "a destructor takes no parameters; 'self' is implicit");
        }
        advance();  // ')'
        if (is_punct("->")) {
            syntax_error(cur_.pos, "a destructor cannot declare a result type; it always "
                                   "returns void");
        }
        if (is_word("pre") || is_word("post")) {
            syntax_error(cur_.pos, "a destructor cannot declare contracts");
        }

        Function destructor;
        destructor.pos = pos;
        destructor.name = "~" + structure.name;
        destructor.result = TypeRef{pos, "void"};
        destructor.params.push_back(Parameter{pos, "self", TypeRef{pos, structure.name}});
        extent(pos, pos, parse_block(destructor.body, "destructor body"));
        structure.destructor = std::move(destructor);
    }

    // The current token is the 'fn' keyword (any 'export' has been consumed).
    void parse_function(Position start, Function& function) {
        advance();  // 'fn'

        function.pos = cur_.pos;
        if (function.is_test && locations_ && cur_.kind == Tok::Ident && !is_reserved(cur_.text))
            locations_->incomplete_tests.emplace(cur_.pos, navigation::TestHeader{cur_.text, function.trace.verifies});
        function.name = expect_name("a function name");

        expect_punct("(", "to open the parameter list");
        if (!is_punct(")")) {
            for (;;) {
                Parameter param;
                param.pos = cur_.pos;
                param.name = expect_name("a parameter name");
                expect_punct(":", "followed by the parameter type");
                param.type = parse_type();
                function.params.push_back(std::move(param));
                if (!is_punct(",")) break;
                advance();
                if (is_punct(")")) break;  // optional trailing comma
            }
        }
        expect_punct(")", "to close the parameter list");

        if (is_punct("->")) {
            advance();
            function.result = parse_type();
        } else {
            function.result = TypeRef{function.pos, "void"};
        }

        while (is_word("pre") || is_word("post")) {
            function.contracts.push_back(parse_contract());
        }

        extent(function.pos, start, parse_block(function.body, "function body"));
        if (function.is_test && locations_) locations_->incomplete_tests.erase(function.pos);
    }

    // Parses one `pre(expr)`, `post(expr)` or `post(name: expr)` clause.  The
    // current token is the contextual 'pre' / 'post' keyword.
    Contract parse_contract() {
        Contract contract;
        contract.kind = cur_.text == "pre" ? Contract::Kind::Pre : Contract::Kind::Post;
        contract.pos = cur_.pos;
        const bool is_post = contract.kind == Contract::Kind::Post;
        advance();
        expect_punct("(", is_post ? "after 'post' to open the postcondition"
                                  : "after 'pre' to open the precondition");
        if (is_post && cur_.kind == Tok::Ident && next_is_single_colon()) {
            name_at(contract.pos);
            contract.binding = expect_name("a postcondition binder name");
            advance();  // ':'
        }
        {
            LiteralScope scope(*this, true);
            contract.predicate = parse_expression();
        }
        expect_punct(")", is_post ? "to close the postcondition"
                                  : "to close the precondition");
        return contract;
    }

    // Reports whether the token after cur_ is a single ':' (not '::'), lexing
    // it through a copy of the lexer so that no input is consumed.  Only valid
    // when cur_ is an identifier, i.e. the lexer is in ordinary token mode.
    bool next_is_single_colon() const {
        Lexer probe = lexer_;
        const Token next = probe.next();
        return next.kind == Tok::Punct && next.text == ":";
    }

    Position parse_block(std::vector<Statement>& body, std::string_view what) {
        LiteralScope scope(*this, true);
        mark(formatting::Role::BlockOpen);
        expect_punct("{", "to open the " + std::string(what));
        const Nesting inside = nesting();
        while (!is_punct("}")) {
            try {
                if (cur_.kind == Tok::End) {
                    unexpected("'}' to close the " + std::string(what));
                }
                start_line(formatting::Before::Line);
                if (is_punct(";")) {  // empty statement
                    advance();
                    continue;
                }
                if (parse_statement(body)) break;  // tail expression ends the block
            } catch (const Diagnostic& d) {
                if (!diagnostics_) throw;
                recover_statement(d, inside);
            }
        }
        const Position end = after_punctuation();
        mark(formatting::Role::BlockClose);
        advance();  // '}'
        return end;
    }

    // Returns true when the parsed statement was a tail expression.
    bool parse_statement(std::vector<Statement>& body, bool cell = false) {
        Statement stmt;
        stmt.pos = cur_.pos;

        if (is_word("let") || is_word("var")) {
            const std::string keyword = cur_.text;
            stmt.is_mutable = keyword == "var";
            advance();
            std::vector<Pattern> patterns = parse_alternatives(true);
            reject_pattern_guard("a " + keyword + " statement");
            stmt.annotation.pos = stmt.pos;
            if (is_punct(":")) {
                advance();
                stmt.annotation = parse_type();
            }
            expect_punct("=", "to initialise the binding");
            const Position init_pos = cur_.pos;
            std::optional<Position> head_literal;
            {
                // Only after the initializer do we know whether the conditional-head rule applies.
                LiteralScope head(*this, true, &head_literal);
                stmt.values.push_back(parse_expression());
            }
            const bool has_else = is_word("else");
            if (has_else) {
                if (last_closed_brace_) {
                    syntax_error(init_pos, "a " + keyword + "-else initializer cannot end with '}'; "
                                           "wrap it in parentheses before 'else'");
                }
                if (head_literal)
                    syntax_error(*head_literal, "wrap the struct or record literal in parentheses in a " +
                                                    keyword + "-else initializer");
                advance();  // 'else'
                stmt.values.push_back(parse_block_expr(keyword + "-else block"));
            }
            const Pattern& first = patterns.front();
            if (!has_else && patterns.size() == 1 && first.kind == Pattern::Kind::Binding) {
                stmt.kind = Statement::Kind::Let;
                stmt.name = first.path;
                if (locations_) locations_->names.emplace(stmt.pos, first.pos);
            } else {
                stmt.kind = Statement::Kind::LetElse;
                stmt.patterns = std::move(patterns);
            }
            if (!cell || cur_.kind != Tok::End)
                expect_punct(";", has_else ? "after the " + keyword + "-else block"
                                           : "after the " + keyword + " binding");
            body.push_back(std::move(stmt));
            return false;
        }

        if (is_word("return")) {
            stmt.kind = Statement::Kind::Return;
            advance();
            if (!is_punct(";")) stmt.values.push_back(parse_expression());
            expect_punct(";", "after the return statement");
            body.push_back(std::move(stmt));
            return false;
        }

        const bool starts_with_if = is_word("if");
        const bool starts_with_match = is_word("match");
        const bool starts_with_while = is_word("while");
        const bool starts_with_for = is_word("for");
        const bool starts_with_brace = is_punct("{");
        stmt.values.push_back(parse_expression());
        if (is_punct(";")) {
            advance();
            stmt.kind = Statement::Kind::Expression;
            body.push_back(std::move(stmt));
            return false;
        }
        if (is_punct("}") || (cell && cur_.kind == Tok::End)) {
            stmt.kind = Statement::Kind::Tail;
            body.push_back(std::move(stmt));
            return true;
        }
        // A standalone 'if', 'match', 'while', 'for' or block needs no ';'
        // before the next statement, but only when nothing (postfix, operator,
        // cast) was applied to it.
        if ((starts_with_if && (stmt.values.front().kind == Expr::Kind::If ||
                                stmt.values.front().kind == Expr::Kind::IfLet)) ||
            (starts_with_match && stmt.values.front().kind == Expr::Kind::Match) ||
            (starts_with_while && (stmt.values.front().kind == Expr::Kind::While ||
                                   stmt.values.front().kind == Expr::Kind::WhileLet)) ||
            (starts_with_for && stmt.values.front().kind == Expr::Kind::For) ||
            (starts_with_brace && stmt.values.front().kind == Expr::Kind::Block)) {
            stmt.kind = Statement::Kind::Expression;
            body.push_back(std::move(stmt));
            return false;
        }
        unexpected("';' after the expression, or '}' if it is the final value");
    }

    // ----- types -----------------------------------------------------------

    // After 'as Range', a '<' can compare a value of a user-defined type.
    // Recognize a delimited type argument without consuming the comparison.
    bool range_cast_argument() const {
        Lexer probe = lexer_;
        const Token first = probe.next();
        if (first.kind != Tok::Ident) return first.kind == Tok::Punct && first.text == "&";
        Token after = probe.next();
        if (after.kind == Tok::Punct && after.text == ",") after = probe.next();
        return after.kind == Tok::Punct && (after.text == ">" || after.text == ">=" || after.text == "<");
    }

    TypeRef parse_type(bool in_cast = false) {
        TypeRef type;
        type.pos = cur_.pos;

        if (is_punct("&")) {
            advance();
            if (!is_word("str")) unexpected("'str' after '&' (only &str is supported)");
            advance();
            type.name = "&str";
            return type;
        }
        if (is_punct("[")) {
            DepthGuard guard(*this, type.pos);
            advance();  // '['
            if (is_punct("]")) unexpected("an element type in the array type [T; N]");
            TypeRef element = parse_type();
            if (is_punct("]")) {
                syntax_error(cur_.pos, "slice types are not supported in this prototype; "
                                       "write a fixed array type such as [i32; 3]");
            }
            expect_punct(";", "between the array element type and its length, e.g. [i32; 3]");
            std::string length = expect_array_length("array type");
            expect_punct("]", "to close the array type");
            type.name = "[" + element.name + ";" + length + "]";
            return type;
        }
        if (cur_.kind != Tok::Ident) unexpected("a type");

        const std::string name = cur_.text;
        if (name == "f64") {
            advance();
            type.name = "f64";
            if (is_punct("[")) type.name += "[" + parse_unit() + "]";
        } else if (name == "i32" || name == "str" || name == "String" ||
                   name == "void" || name == "PatientId" || name == "bool") {
            advance();
            type.name = name;
            if ((name == "i32" || name == "bool") && is_punct("[")) {
                syntax_error(cur_.pos, "unit annotations in this prototype require f64[unit]");
            }
        } else if (name == "Point3") {
            advance();
            expect_punct("<", "after Point3 (write Point3<Lps> or Point3<Ras>)");
            const std::string frame = expect_frame();
            skip_trailing_comma();
            expect_close_angle("to close the Point3 frame argument");
            type.name = "Point3<" + frame + ">";
        } else if (name == "Phi") {
            advance();
            expect_punct("<", "after Phi (write Phi<str>)");
            if (!is_word("str")) unexpected("'str' (only Phi<str> is supported)");
            advance();
            skip_trailing_comma();
            expect_close_angle("to close Phi<str>");
            type.name = "Phi<str>";
        } else if (name == "Affine") {
            advance();
            expect_punct("<", "after Affine (write Affine<Ras,Lps>)");
            std::string from = expect_frame();
            expect_punct(",", "between the Affine frame arguments");
            std::string to = expect_frame();
            skip_trailing_comma();
            expect_close_angle("to close the Affine frame arguments");
            type.name = "Affine<" + from + "," + to + ">";
        } else if (name == "Channel" || name == "Range") {
            advance();
            type.name = name;
            if (is_punct("<") && (name == "Channel" || !in_cast || range_cast_argument())) {
                DepthGuard guard(*this, type.pos);
                mark(formatting::Role::GenericOpen);
                advance();  // '<'
                if (is_punct(">") || is_punct(">=")) unexpected("an element type in " + name + "<T>");
                TypeRef element = parse_type();
                skip_trailing_comma();
                expect_close_angle("to close the " + name + " element type");
                type.name += "<" + element.name + ">";
            } else if (name == "Range" && locations_) {
                locations_->type_names.push_back(FieldName{type.pos, name});
            }
        } else if (name == "task") {
            advance();
            type.name = name;
            if (is_punct("::")) {
                advance();
                type.name += "::" + expect_name("a type name after 'task::'");
            }
        } else if (is_reserved(name) || is_unsupported_primitive(name)) {
            syntax_error(type.pos, "unsupported type '" + name + "'; supported types are i32, f64, "
                                   "f64[unit], &str, str, String, void, bool, PatientId, "
                                   "Point3<Lps|Ras>, Affine<From,To>, Phi<str>, Channel<i32>, Range<i32>, AtomicI32, "
                                   "[T; N] and struct names");
        } else {
            // A user-defined struct or enum name; the checker resolves it.
            if (locations_) locations_->type_names.push_back(FieldName{type.pos, name});
            advance();
            type.name = name;
            if (is_punct("[")) {
                syntax_error(cur_.pos, "unit annotations in this prototype require f64[unit]");
            }
            if (is_punct("::")) {
                syntax_error(cur_.pos, "qualified type paths are not supported; write the "
                                       "struct name alone");
            }
            // After 'as', a '<' is a comparison operator, not a generic list.
            if (!in_cast && is_punct("<")) {
                syntax_error(cur_.pos, "generic type arguments are not supported on struct "
                                       "type '" + name + "'");
            }
        }
        return type;
    }

    // The checker validates the range after parsing.
    std::string expect_array_length(std::string_view what) {
        if (cur_.kind != Tok::Number || !std::all_of(cur_.text.begin(), cur_.text.end(), is_digit)) {
            unexpected("a nonnegative decimal length for the " + std::string(what));
        }
        std::string length = cur_.text;
        advance();
        return length;
    }

    // Parses `[ ... ]` and returns the unit text without whitespace.  Adjacent
    // symbols separated only by whitespace keep a single space so that, e.g.,
    // `[m L]` is never silently read as `mL`.
    std::string parse_unit() {
        const auto count = pieces_ ? pieces_->size() : 0;
        const Position open = cur_.pos;
        advance();  // '['
        std::string text;
        bool previous_was_word = false;
        bool any = false;
        for (;;) {
            if (is_punct("]")) {
                if (!any) {
                    syntax_error(open, "empty unit '[]'; write a unit such as [mg], "
                                       "[mL/h] or [1]");
                }
                finish_raw(count, formatting::Role::Unit);
                advance();
                return text;
            }
            if (cur_.kind == Tok::Ident || cur_.kind == Tok::Number) {
                if (previous_was_word && cur_.spaced) text += ' ';
                text += cur_.text;
                previous_was_word = true;
            } else if (is_punct("[")) {
                // A bracketed UCUM atom such as [degF] inside the unit brackets:
                // exactly '[' name ']' with no whitespace or comment anywhere
                // inside, so `[ degF]` or `[deg F]` is never read as [degF].
                if (previous_was_word && cur_.spaced) text += ' ';
                advance();  // inner '['
                if (cur_.kind == Tok::End) {
                    syntax_error(open, "unterminated unit; close it with ']'");
                }
                if (cur_.kind != Tok::Ident) {
                    syntax_error(cur_.pos, "expected a bracketed UCUM unit name such as "
                                           "[degF] or [degR] after '['");
                }
                if (cur_.spaced) {
                    syntax_error(cur_.pos, "whitespace is not allowed inside a bracketed "
                                           "unit name; write it exactly, e.g. [degF]");
                }
                const std::string full_name = cur_.text;
                const std::string name = full_name.substr(0, 24);  // for messages
                advance();  // name
                if (cur_.kind == Tok::End) {
                    syntax_error(open, "unterminated unit; close it with ']'");
                }
                if (!is_punct("]")) {
                    syntax_error(cur_.pos, "expected ']' directly after '[" + name +
                                               "'; a bracketed unit name is a single "
                                               "word such as [degF] or [degR]");
                }
                if (cur_.spaced) {
                    syntax_error(cur_.pos, "whitespace is not allowed inside the bracketed "
                                           "unit name '[" + name + "]'; write it exactly, "
                                           "e.g. [degF]");
                }
                text += '[';
                text += full_name;
                text += ']';
                previous_was_word = true;
                // The shared advance below consumes the inner ']'.
            } else if (cur_.kind == Tok::Punct &&
                       (cur_.text == "/" || cur_.text == "*" || cur_.text == "^" ||
                        cur_.text == "-" || cur_.text == "(" || cur_.text == ")" ||
                        cur_.text == "." || cur_.text == "%")) {
                text += cur_.text;
                previous_was_word = false;
            } else if (cur_.kind == Tok::End) {
                syntax_error(open, "unterminated unit; close it with ']'");
            } else {
                unexpected("a unit symbol, operator or ']'");
            }
            any = true;
            advance();
        }
    }

    // ----- expressions -----------------------------------------------------

    bool is_assignment_op() const {
        return cur_.kind == Tok::Punct && (cur_.text == "=" || cur_.text == "+=" || cur_.text == "-=" ||
                                           cur_.text == "*=" || cur_.text == "/=");
    }

    // Recursing through the guarded entry also bounds a chain of assignments.
    Expr parse_expression() {
        DepthGuard guard(*this, cur_.pos);
        Expr target = parse_range();
        if (!is_assignment_op()) return target;
        Expr assign = make_node(Expr::Kind::Assign, cur_.pos, cur_.text);
        advance();
        assign.args.push_back(std::move(target));
        assign.args.push_back(parse_expression());
        seal(assign);
        return assign;
    }

    bool is_range_op() const { return cur_.kind == Tok::Punct && is_range_operator(cur_.text); }

    // A range binds more loosely than '||' and more tightly than assignment.  It is
    // non-associative and needs both bounds: the forms with an omitted bound are
    // rejected here (upper) and in parse_primary (lower) rather than misparsed.
    Expr parse_range() {
        Expr lower = parse_disjunction();
        if (!is_range_op()) return lower;
        Expr range = make_node(Expr::Kind::Range, cur_.pos, cur_.text);
        mark(formatting::Role::Range);
        advance();  // '..' or '..='
        if (!begins_operand() && !is_punct("{")) {
            unexpected("an upper bound after '" + range.text + "' (a range needs both bounds, "
                       "e.g. 0" + range.text + "n)");
        }
        range.args.push_back(std::move(lower));
        range.args.push_back(parse_disjunction());
        seal(range);
        if (is_range_op()) {
            syntax_error(cur_.pos, "range operators cannot be chained; write a range with two i32 bounds");
        }
        return range;
    }

    Expr parse_disjunction() {
        Expr left = parse_conjunction();
        while (is_punct("||")) {
            const Position pos = cur_.pos;
            advance();
            Expr right = parse_conjunction();
            left = make_binary("||", pos, std::move(left), std::move(right));
        }
        return left;
    }

    Expr parse_conjunction() {
        Expr left = parse_comparison();
        while (is_punct("&&")) {
            const Position pos = cur_.pos;
            advance();
            Expr right = parse_comparison();
            left = make_binary("&&", pos, std::move(left), std::move(right));
        }
        return left;
    }

    // Creates a node without children (height 1).
    static Expr make_node(Expr::Kind kind, Position pos, std::string text) {
        return Expr{kind, pos, std::move(text), {}, {}, 1, {}, {}, {}};
    }

    bool is_comparison_op() const {
        return cur_.kind == Tok::Punct && is_comparison(cur_.text);
    }

    // Comparisons bind more loosely than arithmetic and are non-associative.
    Expr parse_comparison() {
        Expr left = parse_additive();
        if (!is_comparison_op()) return left;
        std::string op = cur_.text;
        const Position pos = cur_.pos;
        advance();
        Expr right = parse_additive();
        left = make_binary(std::move(op), pos, std::move(left), std::move(right));
        if (is_comparison_op()) {
            syntax_error(cur_.pos, "comparison operators cannot be chained; add parentheses, "
                                   "e.g. (a < b) == c");
        }
        return left;
    }

    // Parses `{ statements }` as a Block expression positioned at the brace.
    Expr parse_block_expr(std::string_view what) {
        DepthGuard guard(*this, cur_.pos);
        Expr block = make_node(Expr::Kind::Block, cur_.pos, {});
        parse_block(block.body, what);
        seal(block);
        return block;
    }

    // A conditional pattern gives the success block its bindings. Only if-let
    // needs a fallback arm. A failed while-let leaves the loop.
    Expr parse_conditional() {
        const bool loop = is_word("while");
        const Position pos = cur_.pos;
        DepthGuard guard(*this, pos);
        advance();
        const bool patterned = is_word("let");
        const auto kind = loop ? (patterned ? Expr::Kind::WhileLet : Expr::Kind::While)
                               : (patterned ? Expr::Kind::IfLet : Expr::Kind::If);
        Expr node = make_node(kind, pos, {});
        if (patterned) {
            advance();
            auto patterns = parse_alternatives(true);
            reject_pattern_guard(loop ? "a while-let" : "an if-let");
            expect_punct("=", loop ? "after the while-let pattern" : "after the if-let pattern");
            node.arms.push_back(MatchArm{std::move(patterns), std::nullopt, 1});
        }
        {
            LiteralScope scope(*this, false); // The brace after the head opens the body.
            node.args.push_back(parse_expression());
        }
        if (!is_punct("{")) unexpected(loop ? "'{' to open the while block" : "'{' to open the if block");
        node.args.push_back(parse_block_expr(loop ? "while block" : "if block"));
        if (!loop) {
            Position fallback = pos;
            if (is_word("else")) {
                fallback = cur_.pos;
                advance();
                if (is_word("if")) node.args.push_back(parse_conditional());
                else if (is_punct("{")) node.args.push_back(parse_block_expr("else block"));
                else unexpected("'{' or 'if' after 'else'");
            }
            if (patterned) {
                node.implicit_else = node.args.size() == 2;
                if (node.implicit_else) node.args.push_back(make_node(Expr::Kind::Block, fallback, {}));
                node.arms.push_back(MatchArm{{Pattern{Pattern::Kind::Wildcard, fallback}}, std::nullopt, 2});
            }
        }
        seal(node);
        return node;
    }

    // Parses `for pattern in iterable { ... }`.  The pattern follows the
    // let / while-let rules (bare binder, '_', alternatives, no guard); the
    // iterable is a condition head, so its '{' opens the body.  Whether the
    // pattern is irrefutable and the iterable a fixed array is the checker's
    // concern.  'for await' is grammatical but outside the running prototype.
    Expr parse_for() {
        const Position pos = cur_.pos;
        DepthGuard guard(*this, pos);
        advance();  // 'for'
        if (is_word("await")) {
            syntax_error(cur_.pos, "'for await' (asynchronous iteration) is not supported in this "
                                   "prototype; iterate a fixed array with 'for pattern in array'");
        }
        Expr node = make_node(Expr::Kind::For, pos, {});
        auto patterns = parse_alternatives(true);
        reject_pattern_guard("a for loop");
        if (!is_word("in")) unexpected("'in' after the for pattern");
        advance();  // 'in'
        node.arms.push_back(MatchArm{std::move(patterns), std::nullopt, 1});
        {
            LiteralScope scope(*this, false); // The brace after the head opens the body.
            node.args.push_back(parse_expression());
        }
        if (!is_punct("{")) unexpected("'{' to open the for block");
        node.args.push_back(parse_block_expr("for block"));
        seal(node);
        return node;
    }

    // Parses a bare 'break' or 'continue' leaf.  Whether it sits inside a loop
    // is the checker's concern.
    Expr parse_jump() {
        const bool is_break = is_word("break");
        Expr node = make_node(is_break ? Expr::Kind::Break : Expr::Kind::Continue, cur_.pos, {});
        advance();
        if (is_break && begins_break_value()) {
            syntax_error(cur_.pos, "a loop takes a bare 'break' without a value");
        }
        return node;
    }

    // After 'break' a value is unsupported.  A range operator counts too, so
    // `break ..5` is not read as a range whose lower bound is the break.
    bool begins_break_value() const { return begins_operand() || is_range_op(); }

    // Reports whether cur_ could begin an operand (see parse_unary and
    // parse_primary).  A '-' or '[' counts, so `break -1` and `break [x]` are
    // not read as arithmetic or indexing on the break.  Delimiters, other
    // operators, '.' and 'as' do not, nor does a '{' in a condition, where it
    // opens the block that follows the condition.
    bool begins_operand() const {
        switch (cur_.kind) {
            case Tok::Number:
            case Tok::String:
            case Tok::FormatStart:
                return true;
            case Tok::Ident:
                return !is_reserved(cur_.text) || cur_.text == "true" || cur_.text == "false" ||
                       cur_.text == "self" || cur_.text == "if" || cur_.text == "match" ||
                       cur_.text == "while" || cur_.text == "for" || cur_.text == "break" ||
                       cur_.text == "continue";
            case Tok::Punct:
                return is_punct("(") || is_punct("[") || is_punct("-") || is_punct("!") ||
                       (is_punct("{") && allow_struct_literal_);
            case Tok::End:
                return false;
        }
        return false;
    }

    // Parses `pattern { '|' pattern }`.  Conditional (let / if-let) patterns
    // additionally accept a bare name that binds the whole value.
    std::vector<Pattern> parse_alternatives(bool conditional) {
        std::vector<Pattern> patterns;
        patterns.push_back(parse_pattern(conditional));
        while (is_punct("|")) {
            mark(formatting::Role::PatternOr);
            advance();
            patterns.push_back(parse_pattern(conditional));
        }
        return patterns;
    }

    void reject_pattern_guard(std::string_view construct) {
        if (is_word("if")) {
            syntax_error(cur_.pos, "pattern guards are only supported on match arms, not in " +
                                       std::string(construct) + "; test the condition inside "
                                       "the block instead");
        }
    }

    std::int32_t pattern_integer() {
        const Position pos = cur_.pos;
        const bool negative = is_punct("-");
        if (negative) { mark(formatting::Role::Prefix); advance(); }
        if (cur_.kind != Tok::Number || !is_decimal_integer(cur_.text))
            unexpected("an i32 integer literal in the match pattern");
        const auto value = parse_i32_literal(cur_.text, negative, pos);
        advance();
        return value;
    }

    Pattern parse_pattern(bool conditional = false) {
        const Position pos = cur_.pos;
        if (is_word("_")) {
            advance();
            return {Pattern::Kind::Wildcard, pos};
        }
        if (is_word("true") || is_word("false")) {
            const auto value = is_word("true") ? 1 : 0;
            advance();
            return {Pattern::Kind::Boolean, pos, value, value};
        }
        constexpr const char* string_range = "range patterns require i32 literals";
        if (cur_.kind == Tok::String) {
            Pattern pattern{Pattern::Kind::String, pos};
            pattern.literal = std::move(cur_.text);
            advance();
            if (is_range_op()) syntax_error(cur_.pos, string_range);
            return pattern;
        }
        if (cur_.kind == Tok::FormatStart)
            syntax_error(pos, "use a plain string literal in a pattern");
        if (cur_.kind == Tok::Ident && !is_reserved(cur_.text)) return parse_variant_pattern(conditional);
        if (conditional && cur_.kind == Tok::Ident) expect_name("a variable name");  // reserved word
        if (cur_.kind != Tok::Number && !is_punct("-"))
            unexpected(conditional ? "a variable name, boolean, string literal, signed i32 literal, "
                                     "i32 range, qualified variant or '_' pattern"
                                   : "a boolean, string literal, signed i32 literal, i32 range, "
                                     "qualified variant or '_' pattern");
        const auto lo = pattern_integer();
        if (!is_range_op()) return {Pattern::Kind::Integer, pos, lo, lo};
        const bool inclusive = is_punct("..=");
        mark(formatting::Role::Range);
        advance();
        if (cur_.kind == Tok::String || cur_.kind == Tok::FormatStart) syntax_error(cur_.pos, string_range);
        const auto end = pattern_integer();
        if (end < lo || (!inclusive && end == lo))
            throw Diagnostic{pos, "E_MATCH", "match range contains no i32 value"};
        return {Pattern::Kind::Integer, pos, lo, inclusive ? end : end - 1};
    }

    // Parses `Type::Variant`, `Type::Variant(a, _)` or
    // `Type::Variant { field, field: name, field: _, .. }`.  The pattern is
    // positioned at the type name and records the variant name separately;
    // resolving either is left to the checker.
    Pattern parse_variant_pattern(bool conditional) {
        Pattern pattern{Pattern::Kind::Variant, cur_.pos};
        const std::string type = expect_name("an enum type name in the pattern");
        if (is_punct("<")) {
            syntax_error(cur_.pos, "generic arguments are not supported in variant patterns");
        }
        if (!is_punct("::") && conditional) {
            if (is_punct("(") || is_punct("{")) {
                syntax_error(pattern.pos, "a variant pattern must be qualified with its enum "
                                          "type, as in Type::Variant; a bare name binds the "
                                          "whole value");
            }
            pattern.kind = Pattern::Kind::Binding;  // whole-value binding, at the identifier
            pattern.path = type;
            return pattern;
        }
        if (!is_punct("::")) {
            syntax_error(pattern.pos, "expected a qualified variant pattern such as '" + type +
                                          "::Variant'; bare name patterns are not supported "
                                          "(use '_' to match any value)");
        }
        advance();  // '::'
        if (is_punct("<")) {
            syntax_error(cur_.pos, "generic arguments are not supported in variant patterns");
        }
        pattern.variant_pos = cur_.pos;
        const std::string variant = expect_name("a variant name after '::' in the pattern");
        if (type == "task" && variant == "Priority" && is_punct("::")) {
            advance();
            pattern.variant_pos = cur_.pos;
            const auto level = job_priority_named(expect_name("a job priority"));
            if (!level) syntax_error(pattern.variant_pos, "expected Low, Normal or High in a job priority pattern");
            pattern.kind = Pattern::Kind::JobPriority;
            pattern.lo = pattern.hi = static_cast<std::int32_t>(*level);
            return pattern;
        }
        if (is_punct("::")) {
            syntax_error(cur_.pos, "a variant pattern is written Type::Variant; longer paths "
                                   "are not supported in patterns");
        }
        pattern.path = type + "::" + variant;

        if (is_punct("(")) {
            pattern.form = VariantForm::Tuple;
            advance();  // '('
            while (!is_punct(")")) {
                // A tuple slot has no field name; only the binder is recorded.
                PatternField slot;
                slot.binder = pattern_binder("a binder name or '_' in the tuple pattern");
                pattern.fields.push_back(std::move(slot));
                if (is_punct(",")) {
                    advance();
                    continue;
                }
                if (!is_punct(")")) unexpected("',' or ')' in the tuple pattern");
            }
            advance();  // ')'
        } else if (is_punct("{")) {
            pattern.form = VariantForm::Record;
            advance();  // '{'
            while (!is_punct("}")) {
                if (is_punct("..")) {
                    pattern.rest = true;
                    advance();  // '..'
                    if (is_punct(",")) advance();
                    if (!is_punct("}")) {
                        unexpected("'}' after '..' (the rest pattern must come last)");
                    }
                    break;
                }
                if (cur_.kind == Tok::End) unexpected("'}' to close the record pattern");
                PatternField entry;
                entry.field.pos = cur_.pos;
                entry.field.name = expect_name("a field name or '..' in the record pattern");
                if (is_punct(":")) {
                    advance();  // ':'
                    entry.binder = pattern_binder("a binder name or '_' after the field name");
                } else {
                    // Shorthand: the field token itself is the binder.
                    entry.binder = entry.field;
                }
                pattern.fields.push_back(std::move(entry));
                if (is_punct(",")) {
                    advance();
                    continue;
                }
                if (!is_punct("}")) unexpected("',' or '}' in the record pattern");
            }
            advance();  // '}'
        }
        return pattern;
    }

    // Parses one payload binder: a name, or '_' to discard the slot.  This
    // stage rejects literal and nested patterns inside a payload.
    FieldName pattern_binder(std::string_view what) {
        if (cur_.kind == Tok::Number || cur_.kind == Tok::String ||
            cur_.kind == Tok::FormatStart || is_punct("-") || is_word("true") ||
            is_word("false")) {
            syntax_error(cur_.pos, "literal patterns are not supported inside a variant "
                                   "payload; bind the value to a name and test it in an "
                                   "'if' guard");
        }
        if (is_range_op()) {
            syntax_error(cur_.pos, "'..' is only supported as the last entry of a record "
                                   "pattern, e.g. Type::Variant { field, .. }");
        }
        FieldName binder;
        binder.pos = cur_.pos;
        binder.name = expect_name(what);
        if (is_punct("::") || is_punct("(") || is_punct("{")) {
            syntax_error(cur_.pos, "nested patterns are not supported inside a variant "
                                   "payload; bind the value to a name and match it "
                                   "separately");
        }
        return binder;
    }

    Expr parse_match() {
        Expr node = make_node(Expr::Kind::Match, cur_.pos, {});
        DepthGuard guard(*this, cur_.pos);
        advance();
        {
            LiteralScope head(*this, false);
            node.args.push_back(parse_expression());
        }
        LiteralScope arm_literals(*this, true);
        mark(formatting::Role::BlockOpen);
        expect_punct("{", "to open the match arms");
        while (!is_punct("}")) {
            start_line(formatting::Before::Line);
            MatchArm arm{};
            arm.patterns = parse_alternatives(false);
            if (is_word("if")) {
                advance();
                arm.guard = node.args.size();
                node.args.push_back(parse_expression());
            }
            expect_punct("=>", "after the match pattern or guard");
            const bool starts_with_block = is_punct("{");
            arm.value = node.args.size();
            node.args.push_back(parse_expression());
            node.arms.push_back(std::move(arm));
            if (is_punct(",")) advance();
            else if (!is_punct("}") && !(starts_with_block && node.args.back().kind == Expr::Kind::Block))
                unexpected("',' between match arms");
        }
        mark(formatting::Role::BlockClose);
        advance();
        seal(node);
        return node;
    }

    // Records the height of a node whose children are complete and rejects it
    // when it exceeds kMaxTreeHeight.  Children were sealed when built, so this
    // is O(number of children) and the whole tree costs O(number of nodes).
    static void seal(Expr& expr) {
        int child_height = 0;
        for (const Expr& child : expr.args) {
            if (child.height > child_height) child_height = child.height;
        }
        for (const Statement& st : expr.body) {
            for (const Expr& child : st.values) {
                if (child.height > child_height) child_height = child.height;
            }
        }
        expr.height = child_height + 1;
        if (expr.height > kMaxTreeHeight) {
            syntax_error(expr.pos, "expression nesting is too deep; split it into smaller "
                                   "'let' bindings");
        }
    }

    static Expr make_binary(std::string op, Position pos, Expr left, Expr right) {
        Expr expr = make_node(Expr::Kind::Binary, pos, std::move(op));
        expr.args.push_back(std::move(left));
        expr.args.push_back(std::move(right));
        seal(expr);
        return expr;
    }

    Expr parse_additive() {
        Expr left = parse_multiplicative();
        while (is_punct("+") || is_punct("-")) {
            std::string op = cur_.text;
            const Position pos = cur_.pos;
            advance();
            Expr right = parse_multiplicative();
            left = make_binary(std::move(op), pos, std::move(left), std::move(right));
        }
        return left;
    }

    Expr parse_multiplicative() {
        Expr left = parse_cast();
        while (is_punct("*") || is_punct("/")) {
            std::string op = cur_.text;
            const Position pos = cur_.pos;
            advance();
            Expr right = parse_cast();
            left = make_binary(std::move(op), pos, std::move(left), std::move(right));
        }
        return left;
    }

    Expr parse_cast() {
        Expr value = parse_unary();
        while (is_word("as")) {
            const Position pos = cur_.pos;
            advance();
            TypeRef type = parse_type(/*in_cast=*/true);
            Expr cast = make_node(Expr::Kind::Cast, pos, std::move(type.name));
            cast.args.push_back(std::move(value));
            seal(cast);
            value = std::move(cast);
        }
        return value;
    }

    Expr parse_unary() {
        if (is_punct("-") || is_punct("!")) {
            mark(formatting::Role::Prefix);
            DepthGuard guard(*this, cur_.pos);
            const Position pos = cur_.pos;
            std::string op = cur_.text;
            advance();
            Expr operand = parse_unary();
            Expr unary = make_node(Expr::Kind::Unary, pos, std::move(op));
            unary.args.push_back(std::move(operand));
            seal(unary);
            return unary;
        }
        return parse_postfix();
    }

    Expr parse_postfix() {
        Expr receiver = parse_primary();
        for (;;) {
            if (is_punct("[")) {
                const Position pos = cur_.pos;
                mark(formatting::Role::IndexOpen);
                advance();  // '['
                if (is_punct("]")) unexpected("an index expression inside '[ ]'");
                Expr index = make_node(Expr::Kind::Index, pos, {});
                index.args.push_back(std::move(receiver));
                {
                    LiteralScope scope(*this, true);
                    index.args.push_back(parse_expression());
                    expect_punct("]", "to close the index");
                }
                seal(index);
                receiver = std::move(index);
                continue;
            }
            if (!is_punct(".")) break;
            advance();
            const Position pos = cur_.pos;
            if (is_word("await")) {
                advance();
                if (is_punct("(")) {
                    syntax_error(cur_.pos, "'.await' is not a method; write 'expr.await' without "
                                           "parentheses");
                }
                Expr await = make_node(Expr::Kind::Await, pos, {});
                await.args.push_back(std::move(receiver));
                seal(await);
                receiver = std::move(await);
                continue;
            }
            std::string member = expect_name("a field or method name after '.'");
            if (!is_punct("(")) {
                Expr field = make_node(Expr::Kind::Field, pos, std::move(member));
                field.args.push_back(std::move(receiver));
                seal(field);
                receiver = std::move(field);
                continue;
            }
            Expr call = make_node(Expr::Kind::Method, pos, std::move(member));
            call.args.push_back(std::move(receiver));
            parse_arguments(call.args);
            seal(call);
            receiver = std::move(call);
        }
        return receiver;
    }

    // Parses `( [expr {, expr} [,]] )`, appending to `args`.
    void parse_arguments(std::vector<Expr>& args) {
        LiteralScope scope(*this, true);
        expect_punct("(", "to open the argument list");
        if (is_punct(")")) {
            advance();
            return;
        }
        for (;;) {
            args.push_back(parse_expression());
            if (!is_punct(",")) break;
            advance();
            if (is_punct(")")) break;  // optional trailing comma
        }
        expect_punct(")", "to close the argument list");
    }

    Expr parse_primary() {
        const Position pos = cur_.pos;
        switch (cur_.kind) {
            case Tok::Number: {
                Expr number = make_node(Expr::Kind::Number, pos, cur_.text);
                advance();
                if (is_punct("[")) number.unit = parse_unit();
                return number;
            }
            case Tok::String: {
                Expr string = make_node(Expr::Kind::String, pos, cur_.text);
                advance();
                return string;
            }
            case Tok::FormatStart:
                return parse_format();
            case Tok::Ident:
                if (cur_.text == "true" || cur_.text == "false") {
                    Expr boolean = make_node(Expr::Kind::Boolean, pos, cur_.text);
                    advance();
                    return boolean;
                }
                if (cur_.text == "if" || cur_.text == "while") return parse_conditional();
                if (cur_.text == "match") return parse_match();
                if (cur_.text == "for") return parse_for();
                if (cur_.text == "break" || cur_.text == "continue") return parse_jump();
                if (cur_.text == "self") {
                    // The checker decides where 'self' is in scope.
                    Expr self = make_node(Expr::Kind::Name, pos, cur_.text);
                    advance();
                    if (is_punct("::") || is_punct("(")) {
                        syntax_error(cur_.pos, "'self' can only be used as a value, e.g. "
                                               "self.field");
                    }
                    return self;
                }
                if (is_reserved(cur_.text)) {
                    syntax_error(pos, "keyword '" + cur_.text + "' cannot start an expression; "
                                      "this construct is not supported in the Salus subset");
                }
                return parse_path();
            case Tok::Punct:
                if (is_punct("(")) {
                    LiteralScope scope(*this, true);
                    mark(formatting::Role::GroupOpen);
                    advance();
                    Expr inner = parse_expression();
                    expect_punct(")", "to close the parenthesised expression");
                    return inner;
                }
                if (is_punct("[")) return parse_array();
                if (is_punct("{")) return parse_block_expr("block expression");
                if (is_range_op()) {
                    syntax_error(pos, "a range needs a lower bound; ranges with an omitted "
                                      "bound are not supported, write both, e.g. 0" +
                                      cur_.text + "n");
                }
                break;
            case Tok::End:
                break;
        }
        unexpected("an expression");
    }

    // Parses an array literal `[]`, `[a, b,]` or a repeat `[value; N]`.  The
    // current token is the opening '['; the node is positioned there.
    Expr parse_array() {
        const Position pos = cur_.pos;
        DepthGuard guard(*this, pos);
        LiteralScope scope(*this, true);
        advance();  // '['
        if (is_punct("]")) {
            advance();
            return make_node(Expr::Kind::Array, pos, {});
        }
        Expr first = parse_expression();
        if (is_punct(";")) {
            advance();
            std::string length = expect_array_length("array repeat expression");
            expect_punct("]", "to close the array repeat expression");
            Expr repeat = make_node(Expr::Kind::Repeat, pos, std::move(length));
            repeat.args.push_back(std::move(first));
            seal(repeat);
            return repeat;
        }
        Expr array = make_node(Expr::Kind::Array, pos, {});
        array.args.push_back(std::move(first));
        while (is_punct(",")) {
            advance();
            if (is_punct("]")) break;  // optional trailing comma
            array.args.push_back(parse_expression());
        }
        expect_punct("]", "to close the array literal");
        seal(array);
        return array;
    }

    // Parses a name or a call path such as `io::println` or
    // `Point3::<Lps>::new`, normalised without whitespace.  A qualified path
    // keeps its full text as a Call (`Shape::Circle(r)`), a Name for a unit
    // variant (`Shape::Empty`) or a Construct for a record variant
    // (`Shape::Box { w, h }`); navigation maps the node to its last segment.
    Expr parse_path() {
        const Position pos = cur_.pos;
        std::string path = expect_name("a name");
        std::string last_segment = path;
        Position last_pos = pos;
        bool qualified = false;
        bool generic = false;          // the path contains '::<...>'
        bool generic_pending = false;  // generic args not yet followed by '::name'

        while (is_punct("::")) {
            qualified = true;
            advance();
            if (is_punct("<")) {
                if (generic_pending || (last_segment != "Point3" && last_segment != "Affine")) {
                    syntax_error(cur_.pos, "generic arguments are only supported as "
                                           "Point3::<Lps|Ras> and Affine::<Ras,Lps>");
                }
                mark(formatting::Role::GenericOpen);
                advance();
                std::string generics = expect_frame();
                if (last_segment == "Affine") {
                    expect_punct(",", "between the Affine frame arguments");
                    generics += "," + expect_frame();
                }
                skip_trailing_comma();
                expect_close_angle("to close the generic arguments");
                path += "::<" + generics + ">";
                generic = true;
                generic_pending = true;
            } else {
                last_pos = cur_.pos;
                last_segment = expect_name("a path segment after '::'");
                path += "::" + last_segment;
                generic_pending = false;
            }
        }

        if (generic_pending) {
            unexpected("'::' and a function name after the generic arguments");
        }
        if (is_punct("(")) {
            if (path == "task::scope" || path == "task::timeout_at") return parse_task_scope(pos, path);
            if (locations_ && qualified) locations_->names.emplace(pos, last_pos);
            Expr call = make_node(Expr::Kind::Call, pos, std::move(path));
            parse_arguments(call.args);
            seal(call);
            return call;
        }
        if (generic) {
            syntax_error(pos, "qualified path '" + path + "' must be called; add an "
                              "argument list such as '()'");
        }
        // An uncalled qualified path names an enum variant: a record variant
        // when initialisers follow, otherwise a unit variant value.  It obeys
        // the same struct literal rule as an unqualified name.
        if (locations_ && qualified) locations_->names.emplace(pos, last_pos);
        if (is_punct("{")) {
            if (allow_struct_literal_) {
                if (head_literal_ && !*head_literal_) *head_literal_ = pos;
                return parse_construct(pos, std::move(path));
            }
            if (brace_opens_named_initializer()) {
                syntax_error(pos, "a struct literal cannot appear directly in an 'if' "
                                  "condition; wrap it in parentheses, e.g. (" + path +
                                  " { ... })");
            }
        }
        return make_node(Expr::Kind::Name, pos, std::move(path));
    }

    // A timed scope has an ordinary deadline expression before the closure.
    Expr parse_task_scope(Position pos, const std::string& path) {
        DepthGuard guard(*this, pos);
        LiteralScope literals(*this, true);
        advance(); // '('
        const bool timed = path == "task::timeout_at";
        Expr node = make_node(timed ? Expr::Kind::Timeout : Expr::Kind::Scope, pos, {});
        if (timed) {
            node.args.push_back(parse_expression());
            expect_punct(",", "between the deadline and the task scope body");
        }
        if (!is_word("async")) unexpected("'async |name| { ... }' as the " + path + " body");
        advance();
        expect_punct("|", "to open the task scope binder, e.g. async |scope| { ... }");
        name_at(pos);
        node.text = expect_name("a task scope name");
        mark(formatting::Role::BinderClose);
        expect_punct("|", "to close the task scope binder");
        if (is_punct("->")) syntax_error(cur_.pos, "the " + path + " body must return void");
        node.args.push_back(parse_block_expr("task scope body"));
        if (is_punct(",")) advance();
        expect_punct(")", "to close " + path + "(...)");
        seal(node);
        return node;
    }

    // With cur_ at '{', reports whether the following tokens are `ident :`
    // (a named field initialiser, which can never begin a block statement).
    bool brace_opens_named_initializer() const {
        Lexer probe = lexer_;
        const Token first = probe.next();
        if (first.kind != Tok::Ident || is_reserved(first.text)) return false;
        const Token second = probe.next();
        return second.kind == Tok::Punct && second.text == ":";
    }

    // Parses `Name { field: expr, shorthand, }`.  The current token is the
    // opening brace; `pos` is the position of the struct name.
    Expr parse_construct(Position pos, std::string name) {
        DepthGuard guard(*this, cur_.pos);
        LiteralScope scope(*this, true);
        Expr node = make_node(Expr::Kind::Construct, pos, std::move(name));
        advance();  // '{'
        while (!is_punct("}")) {
            if (cur_.kind == Tok::End) unexpected("'}' to close the struct literal");
            FieldName field;
            field.pos = cur_.pos;
            field.name = expect_name("a field name in the struct literal");
            if (is_punct(":")) {
                advance();
                node.args.push_back(parse_expression());
            } else {
                // Shorthand: initialised by the variable of the same name.
                node.args.push_back(make_node(Expr::Kind::Name, field.pos, field.name));
            }
            node.fields.push_back(std::move(field));
            if (is_punct(",")) {
                advance();
                continue;
            }
            if (!is_punct("}")) unexpected("',' or '}' in the struct literal");
        }
        advance();  // '}'
        seal(node);
        return node;
    }

    // Parses an f"..." literal.  The current token is FormatStart and the
    // lexer sits just after the opening quote; nothing beyond has been lexed.
    Expr parse_format() {
        Expr format = diagnostics_ ? checked_format_literal() : format_literal();
        cur_.kind = Tok::FormatStart;  // consume the literal: a hole's '}' is inside it
        advance();  // token after the closing quote
        return format;
    }

    // Check mode reads a format literal strictly, without recovery or group tracking.  A
    // failure leaves the lexer inside the literal, so nothing after it can be checked.
    Expr checked_format_literal() {
        auto* const diagnostics = std::exchange(diagnostics_, nullptr);
        try {
            Expr format = format_literal();
            diagnostics_ = diagnostics;
            return format;
        } catch (const Diagnostic&) {
            diagnostics_ = diagnostics;
            lost_ = true;
            throw;
        }
    }

    // Leaves cur_ stale (the FormatStart or the last hole's '}') at the closing quote.
    Expr format_literal() {
        const auto count = pieces_ ? pieces_->size() : 0;
        const Position pos = cur_.pos;
        DepthGuard guard(*this, pos);
        Expr format = make_node(Expr::Kind::Format, pos, {});

        for (;;) {
            FormatPiece piece = lexer_.scan_format_piece(pos);
            if (!piece.text.empty()) {
                format.args.push_back(
                    make_node(Expr::Kind::String, piece.text_pos, std::move(piece.text)));
            }
            if (!piece.hole) {
                seal(format);
                finish_raw(count, formatting::Role::String);
                return format;
            }

            advance();  // first token inside the hole
            if (is_punct("}")) {
                syntax_error(cur_.pos, "empty interpolation '{}' in format string; put an "
                                       "expression inside or write '{{' for a literal brace");
            }
            if (cur_.kind == Tok::End) {
                syntax_error(pos, "unterminated format string; add a closing '\"'");
            }
            {
                LiteralScope scope(*this, true);
                format.args.push_back(parse_expression());
            }
            if (!is_punct("}")) {
                if (cur_.kind == Tok::End) {
                    syntax_error(pos, "unterminated format string; add a closing '\"'");
                }
                unexpected("'}' to close the interpolation (format specifiers are not "
                           "supported)");
            }
            // The lexer now sits just after '}'; continue scanning literal text.
        }
    }

    Lexer lexer_;
    navigation::Syntax* locations_;
    formatting::Pieces* pieces_;
    Token cur_;
    Position last_end_{};  // exclusive end of the most recently consumed token
    bool last_closed_brace_ = false;  // the most recently consumed token was a literal '}'
    int depth_ = 0;
    bool allow_struct_literal_ = true;  // false only in an unparenthesised if/match/while head
    std::optional<Position>* head_literal_ = nullptr;
    // Check mode only.
    std::vector<Diagnostic>* diagnostics_ = nullptr;
    std::size_t limit_ = 0;
    std::string groups_;       // '(', '[' (also for '#[') and '{' consumed and still open
    std::size_t braces_ = 0;   // '{' entries in groups_
    int item_column_ = 1;      // column of the declaration being parsed
    Position resumed_{0, 0};   // last statement taken at a line start without skipping
    bool lost_ = false;        // a format literal failed with the lexer inside it
};

// ---------------------------------------------------------------------------
// Project manifests (.salproj); see project.hpp for the grammar.
// ---------------------------------------------------------------------------

[[noreturn]] void project_error(Position pos, std::string message) {
    throw Diagnostic{pos, "E_PROJECT", std::move(message)};
}

} // namespace

project::Manifest project::parse(std::string_view source) {
    Lexer lexer(source);
    std::optional<std::string> entry, checks, requirements;
    for (Token key = lexer.next(); key.kind != Tok::End; key = lexer.next()) {
        std::optional<std::string>* slot = nullptr;
        if (key.kind == Tok::Ident) {
            if (key.text == "entry") slot = &entry;
            else if (key.text == "checks") slot = &checks;
            else if (key.text == "requirements") slot = &requirements;
        }
        if (!slot) {
            project_error(key.pos, key.kind == Tok::Ident
                ? "unknown manifest key '" + key.text + "'; expected 'entry', 'checks' or 'requirements'"
                : "expected a manifest key ('entry', 'checks' or 'requirements'), found " + describe(key));
        }
        if (*slot) project_error(key.pos, "duplicate manifest key '" + key.text + "'; each key may appear only once");

        const Token value = lexer.next();
        if (value.kind != Tok::String) {
            project_error(value.pos, "expected a double-quoted path after '" + key.text + "', found " + describe(value));
        }
        if (value.text.empty()) project_error(value.pos, "the '" + key.text + "' path is empty");
        if (value.text.find('\0') != std::string::npos) {
            project_error(value.pos, "the '" + key.text + "' path contains a NUL character");
        }
        if (slot == &entry && std::filesystem::path(value.text).extension().string() != ".sal") {
            project_error(value.pos, "the 'entry' path must name a '.sal' source file");
        }

        const Token end = lexer.next();
        if (end.kind != Tok::Punct || end.text != ";") {
            project_error(end.pos, "expected ';' after the '" + key.text + "' path, found " + describe(end));
        }
        *slot = value.text;
    }
    if (!entry) project_error(lexer.position(), "missing required manifest key 'entry'; add entry \"main.sal\";");

    Manifest manifest;
    manifest.checks = checks ? std::move(*checks) : *entry;
    manifest.entry = std::move(*entry);
    manifest.requirements = std::move(requirements);
    return manifest;
}

Program parse(std::string_view source) {
    Program program;
    Parser(source).parse_program(program);
    return program;
}

Program parse_for_check(std::string_view source, std::vector<Diagnostic>& diagnostics, std::size_t limit) {
    Program program;
    Parser parser(source, diagnostics, limit);
    try { parser.check_program(program); }
    catch (const Stop&) { /* limit reached, or the rest cannot be lexed soundly */ }
    return program;
}

formatting::Pieces formatting::parse_pieces(std::string_view source) {
    Program program;
    Pieces pieces;
    Parser(source, nullptr, &pieces).parse_program(program);
    return pieces;
}

Program navigation::parse_document(std::string_view source, Syntax& locations) {
    Program program;
    try { Parser(source, &locations).parse_program(program); }
    catch (const Diagnostic&) { /* Completed declarations still belong to this edit. */ }
    return program;
}

Expr parse_expression(std::string_view source) {
    return Parser(source).single_expression();
}

Statement parse_repl_cell(std::string_view source) {
    return Parser(source).repl_cell();
}

} // namespace salus
