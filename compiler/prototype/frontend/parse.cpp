// Salus 소스를 토큰으로 나누고 재귀 하강 방식으로 파싱한다.
//
// 아래 규칙은 시제품이 허용하는 문법이다. 구문 오류는 E_SYNTAX로 보고한다.
//
//   program    := 'module' dotted ';' { 'import' dotted [ 'as' identifier ] ';' } decl { decl }
//   decl       := { function-attribute } [ 'export' ] [ 'async' ] function | [ 'export' ] structure
//               | [ 'export' ] enumeration
//   dotted     := ident { '.' ident }
//   function   := 'fn' ident '(' [ param { ',' param } [ ',' ] ] ')'
//                 [ '->' type ] { contract } block
//   structure  := 'struct' ident ';'                         (표지 구조체)
//               | 'struct' ident '{' { member } '}'
//   member     := [ 'export' ] ident ':' type ';'
//               | '~' ident '(' ')' block       (소멸자이며, ident는 반드시
//                                                해당 구조체 자신의 이름이어야 하고 최대 하나만 허용된다)
//   enumeration := 'enum' ident '{' [ variant { ',' variant } [ ',' ] ] '}'
//                 ('enum E<T>' 같은 제네릭 열거형은 거부된다)
//   variant    := ident                                          (단위 변형)
//               | ident '(' [ type { ',' type } [ ',' ] ] ')'   (튜플 변형)
//               | ident '{' [ ident ':' type { ',' ident ':' type } [ ',' ] ] '}'
//                                                                (레코드 변형)
//   contract   := 'pre' '(' expr ')' | 'post' '(' [ ident ':' ] expr ')'
//                 ('pre'와 'post'는 문맥 키워드이며 그 밖의 모든 위치에서는 식별자다)
//   param      := ident ':' type
//   block      := '{' { statement | ';' } [ tail ] '}'
//   statement  := binding ident [ ':' type ] '=' expr ';'
//               | binding let-pats [ ':' type ] '=' expr [ 'else' block ] ';'
//                 (그 밖의 패턴이나 'else'가 있으면 LetElse가 된다. let-else
//                  초기화식은 괄호로 감싸지 않은 '}'로 끝날 수 없다)
//               | 'return' [ expr ] ';'
//               | [ 'async' ] function     (블록의 지역 항목)
//               | expr ';'
//               | ifexpr [ ';' ]            (단독 'if'에는 ';'가 필요 없다)
//               | whileexpr [ ';' ]         (단독 'while'에는 ';'가 필요 없다)
//               | forexpr [ ';' ]           (단독 'for'에는 ';'가 필요 없다)
//               | blockexpr [ ';' ]         (단독 '{ ... }'는 뒤에 후위 연산이나 연산자가 오지 않는 한
//                                            ';'가 필요 없다)
//   binding    := 'let' | 'var'             ('var'는 패턴의 모든 이름에 적용된다)
//   tail       := expr                      (블록의 마지막 항목이며 ';'가 없다)
//   type       := 'i32' | 'f64' [ unit ] | '&' 'str' | 'str' | 'String' | 'void' | 'bool'
//               | ident                     (사용자 정의 구조체 또는 열거형 이름)
//               | 'PatientId' | 'Point3' '<' frame [ ',' ] '>'
//               | 'Phi' '<' 'str' [ ',' ] '>'
//               | 'Affine' '<' frame ',' frame [ ',' ] '>'
//               | '[' type ';' length ']'      (고정 배열이며, 슬라이스 [T]는 거부된다)
//               | 'Channel' '<' type [ ',' ] '>' (엔진은 Channel<i32>만 허용한다)
//               | 'Range' '<' type [ ',' ] '>'   (Range<i32>이며, 단독 Range는 구조체 이름일 수 있다)
//   length     := decimal-digits               (범위는 엔진이 검사한다)
//   frame      := 'Lps' | 'Ras'
//   expr       := assignment
//   assignment := range [ assignop assignment ]   (우결합이며 void를 산출한다)
//   assignop   := '=' | '+=' | '-=' | '*=' | '/='
//   range      := disjunction [ ( '..' | '..=' ) disjunction ]
//                 (비결합이다. 양쪽 경계가 모두 필요하므로 '..b', 'a..',
//                  'a..b..c'는 거부된다)
//   disjunction := conjunction { '||' conjunction }
//   conjunction := comparison { '&&' comparison }
//   comparison := additive [ cmpop additive ]   (비결합)
//   cmpop      := '==' | '!=' | '<' | '>' | '<=' | '>='
//   additive   := multiplicative { ('+' | '-') multiplicative }
//   multiplicative := cast { ('*' | '/') cast }
//   cast       := unary { 'as' type }
//   unary      := '-' unary | '!' unary | postfix
//   postfix    := primary { '.' ident '(' args ')' | '.' ident | '.' 'await'
//                         | '[' expr ']' }
//                 (뒤에 '('가 오는 '.' ident는 항상 메서드 호출이고, 그렇지 않으면
//                  필드 접근이다.  숫자 리터럴 바로 뒤의 '['는
//                  항상 그 리터럴의 단위이며, 단독 숫자 리터럴은
//                  인덱싱할 수 없다)
//   args       := [ expr { ',' expr } [ ',' ] ]
//   primary    := number [ unit ] | string | fstring | path [ '(' args ')' ]
//               | 'task' '::' 'scope' '(' 'async' '|' ident '|' block [ ',' ] ')'
//               | 'task' '::' 'timeout_at' '(' expr ',' 'async' '|' ident '|' block [ ',' ] ')'
//               | path '{' [ init { ',' init } [ ',' ] ] '}'    (구조체 리터럴, 또는
//                                                 한정된 경우 레코드 변형)
//               | 'self' | 'true' | 'false' | ifexpr | matchexpr | blockexpr | '(' expr ')'
//               | whileexpr | forexpr | 'break' | 'continue'
//                 ('break'는 값을 받지 않는다. cond 뒤의 블록을 여는 '{'를 제외하고
//                  값을 시작할 수 있는 토큰이 오면 거부된다)
//               | '[' args ']' | '[' expr ';' length ']'
//   init       := ident ':' expr | ident    (축약형이며, 같은 이름의
//                                            변수로 초기화된다)
//   blockexpr  := block
//   ifexpr     := 'if' ( cond | 'let' let-pats '=' cond ) block [ 'else' ( block | ifexpr ) ]
//   whileexpr  := 'while' ( cond | 'let' let-pats '=' cond ) block
//   forexpr    := 'for' let-pats 'in' cond block
//   let-pats   := let-pat { '|' let-pat }   (가드는 없다)
//   let-pat    := pattern | ident           (단독 이름은 값 전체를 바인딩한다)
//   matchexpr  := 'match' cond '{' { pattern { '|' pattern } [ 'if' expr ] '=>' expr [ ',' ] } '}'
//   pattern    := '_' | 'true' | 'false' | string | signed-i32 [ ( '..' | '..=' ) signed-i32 ]
//               | ident '::' ident [ '(' [ binder { ',' binder } [ ',' ] ] ')' | record-pat ]
//   record-pat := '{' [ field-pat { ',' field-pat } [ ',' ] ] '}'
//               | '{' { field-pat ',' } '..' [ ',' ] '}'
//   field-pat  := ident [ ':' binder ]      (축약형은 필드 자신의 이름을 바인딩한다)
//   binder     := ident | pattern           (페이로드에서는 '|'로 대안을 직접 잇지 않는다)
//   cond       := expr이다. 단, 괄호, 대괄호, 인자 목록, 블록 또는
//                 다른 구조체 리터럴 밖에서는 그 안에 구조체 리터럴이 나타날 수 없다
//                 (따라서 'if flag { ... }'의 중괄호는 블록이고
//                 'match Shape::Empty { ... }'는 단위 변형 값을 매칭한다).
//                 한정된 레코드 변형 리터럴도 같은 규칙을 따른다
//   path       := ident { '::' ( ident | '<' frame [ ',' frame ] [ ',' ] '>' ) }
//                 (호출되지 않는 한정 경로는 단위 변형을 가리키며,
//                  제네릭 인자가 있는 경로는 반드시 호출해야 한다)
//   unit       := '[' unit-token { unit-token } ']'
//   unit-token := ident | number | operator | '[' ident ']'
//                 (마지막 항목은 f64[[degF]]나 3[[degR]/h]에서처럼 [degF] 같은
//                  UCUM 대괄호 원자이며, 그 안에는 공백이나 주석이
//                  올 수 없다.  단위 텍스트는 검사기가 검증한다.)
//
// 블록 안의 단독 ';'는 빈 문장이며 그냥 건너뛴다.
//
// 재귀 한도와 별도로, 모든 식 트리의 높이는 트리를 만드는 동안 제한된다
// (각 노드가 자신의 높이를 기록한다). 따라서 좌결합 연산자, 메서드 호출 또는
// 형 변환이 길게 평평하게 이어져도 재귀적인 검사기, 평가기 또는 소멸자가
// 감당하지 못할 만큼 깊은 AST가 만들어지지 않는다.
//
// 진단 메시지는 문자열 리터럴의 내용이나 원본 소스 줄을 절대 인용하지 않는다.

#include "syntax.hpp"
#include "i32.hpp"
#include "integer_unit_convert.hpp"
#include "navigation.hpp"
#include "format.hpp"
#include "project.hpp"
#include "parse_lexer.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace salus {
namespace {

using namespace salus::parse_detail;
// 식(괄호, 단항 연산자, 호출, 보간)의 최대 중첩 깊이다.
// 악의적인 입력에 대해서도 재귀 하강 파서가 합리적인 스택 크기 안에
// 충분히 머물도록 한다.
constexpr int kMaxNesting = 200;

// 표현식 트리의 최대 높이이다(리프의 높이는 1이다).  이는 이후 AST를 순회하는 모든 패스의
// 재귀 깊이를 제한하며, 파서 자체가 반복적으로 구성하는 평탄한 연산자,
// 메서드 및 캐스트 체인도 여기에 포함된다.  인수 목록과 포맷 목록이 넓어지는 것은
// 높이를 늘리지 않는다.
constexpr int kMaxTreeHeight = 1000;


// ---------------------------------------------------------------------------
// 파서
// ---------------------------------------------------------------------------

class Parser {
public:
    explicit Parser(std::string_view source, navigation::Syntax* locations = nullptr,
                    formatting::Pieces* pieces = nullptr, std::uint32_t file = 0,
                    std::vector<formatting::SyntaxNode>* items = nullptr, bool doc_omissions = false,
                    const DocModules* doc_modules = nullptr, bool doc_constants = false,
                    bool split_format_pieces = false)
        : lexer_(source, file), locations_(locations), pieces_(pieces), items_(items), doc_omissions_(doc_omissions),
          doc_modules_(doc_modules), doc_constants_(doc_constants), split_format_pieces_(split_format_pieces) {
        advance();
    }

    // 검사 모드이다; check_program은 첫 토큰에서도 복구할 수 있도록 첫 토큰을 렉싱한다.
    Parser(std::string_view source, std::vector<Diagnostic>& diagnostics, std::size_t limit, bool doc_omissions,
           const DocModules* doc_modules, formatting::Pieces* pieces = nullptr, bool split_format_pieces = false)
        : lexer_(source), locations_(nullptr), pieces_(pieces), diagnostics_(&diagnostics), limit_(limit),
          doc_omissions_(doc_omissions), doc_modules_(doc_modules), split_format_pieces_(split_format_pieces) {}

    Expr single_expression() {
        Expr expr = parse_expression();
        if (cur_.kind != Tok::End) unexpected("end of expression");
        return expr;
    }

    TypeExpr single_type() {
        TypeExpr type = parse_type();
        if (cur_.kind != Tok::End) unexpected("end of type");
        return type;
    }

    Statement repl_cell() {
        std::vector<Statement> statements;
        parse_statement(statements, true);
        if (cur_.kind != Tok::End) unexpected("end of REPL cell");
        return std::move(statements.front());
    }

    // 파일이 선언으로 바로 시작하면 나머지가 온전히 파싱되는지 먼저 확인한다. 이 경우에만 편집기에 모듈 선언을 추가할 위치를 제공한다.
    void parse_program(Program& program) {
        if (locations_ && (is_word("import") || begins_item())) {
            // 나머지가 엄격하게 파싱될 때만 헤더를 제공한다. 불완전한 파일은 인덱스에서 제외한다.
            auto& missing = locations_->missing_module;
            const Position first = cur_.pos;
            locations_ = nullptr;
            Program probe;
            parse_after_module(probe);
            missing = first;
            return;
        }
        concrete_item(formatting::SyntaxKind::Module, [&] { parse_module(program); });
        parse_after_module(program);
    }

    void parse_after_module(Program& program) {
        while (begins_import())
            concrete_item(formatting::SyntaxKind::Import, [&] { parse_import(program); });
        require_declaration(program);
        while (cur_.kind != Tok::End) {
            item_column_ = cur_.pos.column;
            if (!locations_) {
                concrete_item(formatting::SyntaxKind::Declaration, [&] { parse_item(program); });
                continue;
            }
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

    // 검사 모드에서는 import, 선언, 문장의 구문 오류를 기록한 뒤 다음 항목부터 파싱을 재개한다.
    void check_program(Program& program) {
        try { advance(); } catch (const Diagnostic& d) { report(d); }
        checked_header([&] { parse_module(program); });
        while (begins_import()) checked_header([&] { parse_import(program); });
        try { require_declaration(program); } catch (const Diagnostic& d) { report(d); }
        while (cur_.kind != Tok::End) {
            const Lexer saved = lexer_;
            const Token first = cur_;
            item_column_ = first.pos.column;
            groups_.clear();
            braces_ = 0;
            try { parse_item(program); }
            catch (const ItemBoundary&) { /* cur_는 다음 선언을 시작한다 */ }
            catch (const Diagnostic& d) {
                report(d);
                skip_item(saved, first);
            }
        }
    }

private:
    // 중괄호를 미리 찾는 탐색은 진단·편집기 위치를 남기거나 구문 복구를 다시 시작하지 않는다.
    Parser(const Lexer& lexer, const Token& token)
        : lexer_(lexer), locations_(nullptr), pieces_(nullptr), cur_(token), probe_(true) {}

    template <typename Parse>
    void concrete_item(formatting::SyntaxKind kind, Parse&& parse) {
        const auto begin = lexer_.token_begin();
        parse();
        if (items_) items_->push_back({kind, begin, last_item_token_end_, std::nullopt});
    }

    void parse_module_attribute(Program& program) {
        const Position attr_pos = cur_.pos;
        advance(); // '#!['
        if (!is_word("safety_class")) {
            syntax_error(cur_.pos, "unknown module attribute; supported: #![safety_class(A|B|C)]");
        }
        advance();
        expect_punct("(", "after safety_class");
        if (!is_word("A") && !is_word("B") && !is_word("C")) {
            syntax_error(cur_.pos, "safety_class must be A, B, or C");
        }
        const char cls = cur_.text[0];
        advance();
        expect_punct(")", "after safety_class level");
        expect_punct("]", "to close module attribute");
        if (program.safety_class) {
            syntax_error(attr_pos, "duplicate #![safety_class(...)] attribute");
        }
        program.safety_class = cls;
        program.safety_class_pos = attr_pos;
    }

    void parse_module(Program& program) {
        while (is_punct("#![")) {
            parse_module_attribute(program);
        }
        if (!is_word("module")) {
            syntax_error(cur_.pos, "a Salus source file must begin with 'module <name>;', "
                                   "e.g. module clinic.dosing;");
        }
        advance();
        program.module_pos = cur_.pos;
        program.module_name = parse_dotted_name("module name");
        expect_punct(";", "after the module declaration");
    }

    bool begins_import() const {
        if (is_word("import")) return true;
        if (!is_word("export")) return false;
        Lexer probe = lexer_;
        try {
            const Token next = probe.next();
            return next.kind == Tok::Ident && next.text == "import";
        }
        catch (const Diagnostic&) { return false; }
    }

    void parse_import(Program& program) {
        start_line(formatting::Before::Line);
        const bool exporting = is_word("export");
        if (exporting) advance();
        advance();
        Import imported;
        imported.pos = cur_.pos;
        bool selected = false;
        imported.name = parse_dotted_name("import name", exporting, exporting ? nullptr : &selected, &imported.member_pos);
        if (selected && is_punct("*")) {
            imported.wildcard = true;
            advance();
        } else if (exporting || selected) {
            if (exporting && is_library_import(imported.name) && imported.name != standard_geometry_module)
                throw Diagnostic{imported.pos, "E_MODULE_UNSUPPORTED", "re-exports are only supported for local modules"};
            auto& members = exporting ? imported.reexports : imported.selections;
            advance(); // '{'
            do {
                Reexport item{FieldName{cur_.pos, expect_name(exporting ? "a name to re-export" : "a name to import")}, {}};
                if (is_word("as")) {
                    advance();
                    item.alias = {cur_.pos, expect_name(exporting ? "a re-export alias" : "an imported member alias")};
                }
                members.push_back(std::move(item));
                if (!is_punct(",")) break;
                advance();
            } while (!is_punct("}"));
            expect_punct("}", exporting ? "after the named re-exports" : "after the selected imports");
        } else if (is_word("as")) {
            advance();
            imported.alias_pos = cur_.pos;
            imported.alias = expect_name("an import alias");
            const auto dot = imported.name.rfind('.');
            const auto parent = std::string_view(imported.name).substr(0, dot);
            if (is_library_import(imported.name) && imported.name != standard_geometry_module &&
                parent != standard_geometry_module &&
                (!doc_modules_ || (!doc_modules_->contains(imported.name) && !doc_modules_->contains(parent))))
                throw Diagnostic{imported.alias_pos, "E_MODULE_UNSUPPORTED", "import aliases are only supported for local modules"};
        }
        program.imports.push_back(std::move(imported));
        expect_punct(";", "after the import");
    }

    void require_declaration(const Program& program) const {
        if (cur_.kind == Tok::End && std::ranges::none_of(program.imports, [](const Import& i) { return !i.reexports.empty(); })) {
            syntax_error(cur_.pos, "expected at least one function declaration "
                                   "('fn name() { ... }')");
        }
    }
    std::string attribute_id() {
        if (cur_.kind != Tok::String) unexpected("a quoted trace ID");
        if (!valid_trace_id(cur_.text))
            syntax_error(cur_.pos, "trace IDs must start with an ASCII letter or digit and contain only letters, digits, '-', '_' or '.'");
        std::string id = cur_.text;
        advance();
        return id;
    }

    struct StructAttributes {
        std::vector<FieldName> derives;
        bool repr_c = false;
        std::optional<Position> repr_pos{};
    };

    void function_attribute(Function& fn, StructAttributes& attrs) {
        advance(); // '#['
        const Position pos = cur_.pos;
        if (is_word("derive")) {
            advance();
            expect_punct("(", "after 'derive'");
            if (is_punct(")")) syntax_error(cur_.pos, "#[derive(...)] requires at least one derive name");
            for (;;) {
                const Position name_pos = cur_.pos;
                std::string name = expect_name("a derive name");
                attrs.derives.push_back(FieldName{name_pos, std::move(name)});
                if (!is_punct(",")) break;
                advance();
                if (is_punct(")")) break;
            }
            expect_punct(")", "after derive arguments");
            expect_punct("]", "to close the derive attribute");
            start_line(formatting::Before::Line);
            return;
        }
        if (is_word("repr")) {
            advance();
            expect_punct("(", "after 'repr'");
            if (is_punct(")")) syntax_error(cur_.pos, "#[repr(...)] currently only supports `C`");
            const Position arg_pos = cur_.pos;
            std::string layout = expect_name("a layout representation such as `C`");
            if (layout != "C") syntax_error(arg_pos, "#[repr(...)] currently only supports `C`");
            if (is_punct(",")) {
                advance();
                if (!is_punct(")")) syntax_error(cur_.pos, "#[repr(...)] currently only supports `C`");
            }
            expect_punct(")", "after repr arguments");
            expect_punct("]", "to close the repr attribute");
            if (attrs.repr_c) syntax_error(pos, "duplicate #[repr(C)]");
            attrs.repr_c = true;
            attrs.repr_pos = pos;
            start_line(formatting::Before::Line);
            return;
        }
        if (is_word("test")) {
            if (fn.is_test) syntax_error(pos, "duplicate #[test]");
            fn.is_test = true;
            advance();
            if (is_punct("(")) {
                advance();
                fn.trace.test_id = attribute_id();
                expect_punct(")", "after test ID");
            }
        } else if (is_word("test_only")) {
            if (fn.is_test_only) syntax_error(pos, "duplicate #[test_only]");
            fn.is_test_only = true;
            advance();
        } else if (is_word("init")) {
            if (fn.is_init) syntax_error(pos, "duplicate #[init]");
            fn.is_init = true;
            advance();
        } else {
            if (!is_word("req") && !is_word("risk_control") && !is_word("verifies"))
                unexpected("a function attribute: test, test_only, init, req, risk_control or verifies");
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
        StructAttributes attrs;
        while (is_punct("#[")) {
            function_attribute(function, attrs);
        }
        const bool has_fn_attr = function.is_test || function.is_init ||
            !function.trace.requirements.empty() || !function.trace.controls.empty() ||
            !function.trace.verifies.empty();
        auto reject_struct_only_attrs = [&] {
            if (!attrs.derives.empty())
                syntax_error(attrs.derives.front().pos, "#[derive(...)] is only allowed on struct declarations");
            if (attrs.repr_c)
                syntax_error(*attrs.repr_pos, "#[repr(C)] is only allowed on struct declarations");
        };
        if (!function.is_test && !function.trace.verifies.empty())
            syntax_error(start, "#[verifies] requires #[test] on the same function");
        if (function.is_test && (!function.trace.requirements.empty() || !function.trace.controls.empty()))
            syntax_error(start, "put #[req] and #[risk_control] on an implementation function");
        if (function.is_test_only &&
            (function.is_test || !function.trace.requirements.empty() || !function.trace.controls.empty() ||
             !function.trace.verifies.empty()))
            syntax_error(start, "#[test_only] cannot be combined with #[test], #[req], #[risk_control] or #[verifies]");
        const bool exported = is_word("export");
        if (exported) advance();
        const bool async = is_word("async");
        if (async) {
            advance();
            if (!is_word("fn")) unexpected("'fn' after 'async' (only functions can be async)");
        }
        if (is_word("constexpr")) {
            function.is_constexpr = true;
            advance();
            if (!is_word("fn")) unexpected("'fn' after 'constexpr'");
        }
        if (is_word("fn")) {
            reject_struct_only_attrs();
            function.is_async = async;
            function.exported = exported;
            parse_function(start, function);
            program.functions.push_back(std::move(function));
        } else if (has_fn_attr) {
            unexpected("a function declaration after the attribute");
        } else if (is_word("type")) {
            reject_struct_only_attrs();
            Structure range = parse_range_type(start);
            range.exported = exported;
            range.is_test_only = function.is_test_only;
            program.structures.push_back(std::move(range));
        } else if (is_word("struct")) {
            std::vector<Function> associated;
            Structure structure = parse_structure(start, &associated);
            structure.exported = exported;
            structure.derives = std::move(attrs.derives);
            structure.repr_c = attrs.repr_c;
            structure.repr_pos = attrs.repr_pos;
            structure.is_test_only = function.is_test_only;
            if (structure.destructor) structure.destructor->is_test_only = function.is_test_only;
            expand_struct_derives(structure, associated);
            if (structure.is_test_only) {
                for (Function& method : associated) method.is_test_only = true;
            }
            program.structures.push_back(std::move(structure));
            std::ranges::move(associated, std::back_inserter(program.functions));
        } else if (is_word("enum")) {
            reject_struct_only_attrs();
            program.structures.push_back(parse_enum(start));
            program.structures.back().exported = exported;
            program.structures.back().is_test_only = function.is_test_only;
        } else if (is_word("const")) {
            reject_struct_only_attrs();
            program.constants.push_back(parse_module_constant(start, exported, function.is_test_only));
        } else if (is_word("concept")) {
            reject_struct_only_attrs();
            if (function.is_test_only) syntax_error(start, "#[test_only] is not allowed on concept declarations");
            program.concepts.push_back(parse_concept(start, exported));
        } else if (is_word("impl")) {
            reject_struct_only_attrs();
            if (function.is_test_only) syntax_error(start, "#[test_only] is not allowed on impl blocks");
            if (exported) syntax_error(start, "an impl block cannot be marked `export`");
            std::vector<Function> methods;
            program.impls.push_back(parse_impl(start, methods));
            std::ranges::move(methods, std::back_inserter(program.functions));
        } else if (is_word("extern")) {
            reject_struct_only_attrs();
            if (function.is_test_only) syntax_error(start, "#[test_only] is not allowed on extern blocks");
            parse_extern_block(program, exported);
        } else {
            reject_struct_only_attrs();
            if (function.is_test_only) syntax_error(start, "#[test_only] is not allowed on this declaration");
            unexpected("'fn', 'struct' or 'enum' to begin a declaration");
        }
    }

    void parse_extern_block(Program& program, bool exported) {
        const Position start = cur_.pos;
        advance(); // 'extern'
        if (cur_.kind != Tok::String) unexpected("an ABI string literal such as \"C\" after 'extern'");
        const std::string abi = cur_.text;
        if (abi != "C") syntax_error(cur_.pos, "unsupported extern ABI \"" + abi + "\"; only \"C\" is supported");
        advance();
        expect_punct("{", "to open the extern \"C\" block");
        while (!is_punct("}")) {
            if (cur_.kind == Tok::End) unexpected("'}' to close the extern \"C\" block");
            if (!is_word("fn")) unexpected("'fn' inside extern \"C\" block");
            ExternFunction ext;
            ext.pos = cur_.pos;
            ext.abi = abi;
            ext.exported = exported;
            advance(); // 'fn'
            ext.name = expect_name("an extern function name");
            expect_punct("(", "before extern function parameters");
            if (!is_punct(")")) {
                for (;;) {
                    Parameter p;
                    p.pos = cur_.pos;
                    p.name = expect_name("a parameter name");
                    expect_punct(":", "before the parameter type");
                    p.type = parse_type();
                    ext.params.push_back(std::move(p));
                    if (!is_punct(",")) break;
                    advance();
                    if (is_punct(")")) break;
                }
            }
            expect_punct(")", "to close extern function parameters");
            if (is_punct("->")) {
                advance();
                ext.result = parse_type();
            } else {
                ext.result = TypeExpr::unit_type(ext.pos);
            }
            expect_punct(";", "after extern function declaration");
            program.extern_functions.push_back(std::move(ext));
        }
        advance(); // '}'
        (void)start;
    }

    static bool should_emit_derive_clone_call(const TypeExpr& type) {
        switch (type.kind) {
        case TypeExpr::Kind::Empty:
        case TypeExpr::Kind::Unit:
        case TypeExpr::Kind::Quantity:
        case TypeExpr::Kind::Ref:
        case TypeExpr::Kind::Slice:
        case TypeExpr::Kind::RawPtr:
        case TypeExpr::Kind::Array:
        case TypeExpr::Kind::Tuple:
        case TypeExpr::Kind::FnPtr:
            return false;
        case TypeExpr::Kind::Optional:
            return true;
        case TypeExpr::Kind::Named: {
            const std::string_view type_name = type.base;
            if (type_name == "i32" || type_name == "i64" || type_name == "u8" || type_name == "u16" ||
                type_name == "u32" || type_name == "u64" || type_name == "f32" || type_name == "f64" ||
                type_name == "bool" || type_name == "str" || type_name == "void" ||
                type_name == "usize" || type_name == "Duration" ||
                type_name == "RoundingMode" || type_name == "task::Priority" ||
                type_name == "LoincCode" || type_name == "SnomedCode" || type_name == "AtomicI32" ||
                is_live_handle_name(type_name)) {
                return false;
            }
            return true;
        }
        case TypeExpr::Kind::Generic: {
            static constexpr std::string_view kNonCloneBases[] = {
                "Code", "Kcd", "Point3", "Affine", "Range", "Cell", "Channel", "Weak",
                "Mutex", "RwLock", "MutexGuard", "RwLockReadGuard", "RwLockWriteGuard", "Future"
            };
            for (const auto base : kNonCloneBases) {
                if (type.base == base) return false;
            }
            return true;
        }
        }
        return true;
    }

    // 격리된 컴파일 시점 derive 확장기: 파일·네트워크·외부 I/O 없이 순수 AST 변환만 수행한다(최대 256필드).
    static void expand_struct_derives(const Structure& structure, std::vector<Function>& associated) {
        constexpr std::size_t kMaxDeriveFields = 256;
        for (const FieldName& derive : structure.derives) {
            if (derive.name != "Clone") continue;
            if (structure.fields.size() > kMaxDeriveFields)
                throw Diagnostic{derive.pos, "E_TYPE", "#[derive(Clone)] exceeds the 256-field expansion limit"};
            Function clone_fn;
            clone_fn.name = structure.name + "::clone";
            clone_fn.associated_type = structure.name;
            clone_fn.pos = derive.pos;
            clone_fn.exported = structure.exported;
            const auto tps = structure.all_type_parameters();
            std::string target_spelling = structure.name;
            std::vector<TypeExpr> tp_args;
            if (!tps.empty()) {
                clone_fn.type_parameter = tps[0];
                for (std::size_t i = 1; i < tps.size(); ++i) {
                    clone_fn.extra_type_parameters.push_back(tps[i]);
                    clone_fn.extra_type_bounds.push_back(std::nullopt);
                }
                clone_fn.uses_receiver_type_parameter = true;
                target_spelling += "<";
                tp_args.reserve(tps.size());
                for (std::size_t i = 0; i < tps.size(); ++i) {
                    if (i) target_spelling += ", ";
                    target_spelling += tps[i].name;
                    tp_args.push_back(TypeExpr::named(tps[i].pos, tps[i].name));
                }
                target_spelling += ">";
            }
            TypeExpr target_type = tp_args.empty()
                ? TypeExpr::named(derive.pos, structure.name)
                : TypeExpr::generic(derive.pos, structure.name, tp_args);
            Parameter self_param;
            self_param.pos = derive.pos;
            self_param.name = "self";
            self_param.type = TypeExpr::ref(derive.pos, target_type, false);
            clone_fn.params.push_back(std::move(self_param));
            clone_fn.result = std::move(target_type);

            Expr construct;
            construct.kind = Expr::Kind::Construct;
            construct.pos = derive.pos;
            construct.text = target_spelling;
            if (!tp_args.empty()) {
                construct.path_generic = std::make_shared<PathGeneric>(
                    PathGeneric{structure.name, std::move(tp_args), ""});
            }
            for (const Parameter& field : structure.fields) {
                construct.fields.push_back(FieldName{field.pos, field.name});
                Expr self_ref;
                self_ref.kind = Expr::Kind::Name;
                self_ref.pos = field.pos;
                self_ref.text = "self";

                Expr access;
                access.kind = Expr::Kind::Field;
                access.pos = field.pos;
                access.text = field.name;
                access.args.push_back(std::move(self_ref));

                if (should_emit_derive_clone_call(field.type)) {
                    Expr cloned;
                    cloned.kind = Expr::Kind::Method;
                    cloned.pos = field.pos;
                    cloned.text = "clone";
                    cloned.args.push_back(std::move(access));
                    construct.args.push_back(std::move(cloned));
                } else {
                    construct.args.push_back(std::move(access));
                }
            }
            Statement tail{Statement::Kind::Tail, derive.pos, {}, {}, {}};
            tail.values.push_back(std::move(construct));
            clone_fn.body.push_back(std::move(tail));
            associated.push_back(std::move(clone_fn));
        }
    }

    bool begins_item() const {
        return is_punct("#[") || is_word("fn") || is_word("struct") || is_word("enum") ||
               is_word("const") || is_word("type") || is_word("concept") || is_word("impl") ||
               is_word("export") || is_word("async") || is_word("constexpr");
    }

    ConceptDecl parse_concept(Position start, bool exported) {
        advance(); // concept
        ConceptDecl decl;
        decl.pos = cur_.pos;
        decl.name = expect_name("a concept name");
        decl.exported = exported;
        expect_punct("{", "to open the concept body");
        while (!is_punct("}") && cur_.kind != Tok::End) {
            if (is_word("type")) {
                advance();
                FieldName assoc{cur_.pos, expect_name("an associated type name")};
                expect_punct(";", "after the associated type declaration");
                decl.associated_types.push_back(std::move(assoc));
                continue;
            }
            if (!is_word("fn")) unexpected("'fn' or 'type' in concept body");
            advance();
            ConceptMethod method;
            method.pos = cur_.pos;
            method.name = expect_name("a concept method name");
            expect_punct("(", "to open the concept method parameter list");
            if (!is_punct(")")) {
                for (;;) {
                    Parameter param;
                    param.pos = cur_.pos;
                    if (is_word("self") || is_punct("&")) {
                        if (!method.params.empty() || !method.receiver.empty())
                            syntax_error(param.pos, "a method receiver must be the first parameter");
                        std::string prefix;
                        if (is_punct("&")) {
                            mark(formatting::Role::Prefix);
                            advance();
                            prefix = "&";
                            if (is_word("mut")) {
                                prefix = "&mut ";
                                advance();
                            }
                        }
                        if (!is_word("self")) syntax_error(param.pos, "a method receiver must be self, &self or &mut self");
                        advance();
                        method.receiver = prefix + "self";
                    } else {
                        param.name = expect_name("a parameter name");
                        expect_punct(":", "followed by the parameter type");
                        param.type = parse_type();
                        method.params.push_back(std::move(param));
                    }
                    if (!is_punct(",")) break;
                    advance();
                    if (is_punct(")")) break;
                }
            }
            expect_punct(")", "to close the concept method parameter list");
            if (is_punct("->")) {
                advance();
                method.result = parse_type();
            } else {
                method.result = TypeExpr::unit_type(method.pos);
            }
            expect_punct(";", "after the concept method signature");
            decl.methods.push_back(std::move(method));
        }
        const Position end = cur_.pos;
        expect_punct("}", "to close the concept body");
        extent(decl.pos, start, end);
        return decl;
    }

    ImplDecl parse_impl(Position start, std::vector<Function>& methods) {
        advance(); // impl
        ImplDecl decl;
        decl.pos = start;
        std::vector<FieldName> impl_type_params;
        if (is_punct("<")) {
            mark(formatting::Role::GenericOpen);
            advance();
            impl_type_params.push_back(FieldName{cur_.pos, expect_name("an impl type parameter")});
            while (is_punct(",")) {
                advance();
                if (is_punct(">") || is_punct(">>")) break;
                const Position next_pos = cur_.pos;
                FieldName extra{next_pos, expect_name("an impl type parameter")};
                if (std::ranges::any_of(impl_type_params,
                                        [&](const FieldName& p) { return p.name == extra.name; })) {
                    syntax_error(next_pos, "duplicate impl type parameter '" + extra.name + "'");
                }
                impl_type_params.push_back(std::move(extra));
            }
            expect_close_angle("to close impl type parameters");
        }
        decl.concept_pos = cur_.pos;
        decl.concept_name = expect_name("a concept name");
        if (is_punct("::")) {
            advance();
            decl.concept_name += "::" + expect_name("a concept name after '::'");
        }
        if (!is_word("for")) unexpected("'for' after the concept name in impl");
        advance();
        decl.type_parameters = impl_type_params;
        decl.target_pos = cur_.pos;
        decl.target_type = expect_type_path("a target type name");
        std::string receiver_spelling = decl.target_type;
        if (is_punct("<")) {
            mark(formatting::Role::GenericOpen);
            advance();
            decl.target_type_args.push_back(parse_type());
            while (is_punct(",")) {
                advance();
                if (is_punct(">") || is_punct(">>")) break;
                decl.target_type_args.push_back(parse_type());
            }
            expect_close_angle("to close target type arguments in impl");
            receiver_spelling += "<";
            for (std::size_t idx = 0; idx < decl.target_type_args.size(); ++idx) {
                if (idx) receiver_spelling += ", ";
                receiver_spelling += decl.target_type_args[idx].name;
            }
            receiver_spelling += ">";
        }
        expect_punct("{", "to open the impl body");
        while (!is_punct("}") && cur_.kind != Tok::End) {
            if (is_word("type")) {
                advance();
                FieldName assoc{cur_.pos, expect_name("an associated type name")};
                expect_punct("=", "to bind the associated type");
                TypeExpr target = parse_type();
                expect_punct(";", "after the associated type binding");
                decl.associated_types.emplace_back(std::move(assoc), std::move(target));
                continue;
            }
            const Position method_start = cur_.pos;
            Function fn;
            fn.associated_type = decl.target_type;
            fn.associated_receiver_type = receiver_spelling;
            fn.associated_receiver_type_args = decl.target_type_args;
            if (!impl_type_params.empty()) {
                fn.type_parameter = impl_type_params[0];
                for (std::size_t i = 1; i < impl_type_params.size(); ++i) {
                    fn.extra_type_parameters.push_back(impl_type_params[i]);
                    fn.extra_type_bounds.push_back(std::nullopt);
                }
                fn.uses_receiver_type_parameter = true;
            }
            if (!is_word("fn")) unexpected("'fn' or 'type' in impl body");
            parse_function(method_start, fn);
            const auto sep = fn.name.rfind("::");
            const std::string short_name = sep == std::string::npos ? fn.name : fn.name.substr(sep + 2);
            decl.method_names.push_back(short_name);
            decl.method_positions.push_back(fn.pos);
            methods.push_back(std::move(fn));
        }
        const Position end = cur_.pos;
        expect_punct("}", "to close the impl body");
        extent(decl.pos, start, end);
        return decl;
    }

    Constant parse_module_constant(Position start, bool exported, bool is_test_only = false) {
        advance();
        const Position at = cur_.pos;
        auto name = expect_name("the constant name");
        expect_punct(":", "before the constant type");
        auto type = parse_type();
        expect_punct("=", "to initialise the constant");
        std::optional<Expr> initializer;
        if (doc_constants_ && exported && is_punct("..")) {
            advance();
            if (!is_punct(".") || cur_.spaced) unexpected("an adjacent '.' in the omitted constant value");
            advance();
        } else {
            initializer = parse_expression();
        }
        expect_punct(";", "after the constant declaration");
        extent(at, start, last_end_);
        return {std::move(name), at, std::move(type), std::move(initializer), exported, is_test_only};
    }

    void skip_document_token() {
        if (cur_.kind != Tok::FormatStart) { advance(); return; }
        // 보간 내부에 나타나는 식별자를 인덱싱하지 않고 보간을 건너뛴다.
        Parser skip = *this;
        skip.locations_ = nullptr;
        skip.parse_format();
        lexer_ = skip.lexer_;
        cur_ = std::move(skip.cur_);
    }

    // 알려진 어휘 경계에서 다시 시작한다. 속성 스택 전체를 소비하여
    // 깨진 선언이 마지막 속성만 가진 채 다시 나타나지 않게 한다.
    void skip_broken_item() {
        const Position start = cur_.pos;
        while (is_punct("#[")) {
            advance();
            while (cur_.kind != Tok::End && !begins_item() && !is_punct("]")) skip_document_token();
            if (!is_punct("]")) return;
            advance();
        }
        if (is_word("export")) advance();
        if (is_word("async") || is_word("constexpr")) advance();
        if (is_word("fn") || is_word("struct") || is_word("enum") || is_word("type") ||
            is_word("const") || is_word("concept") || is_word("impl")) advance();
        int braces = 0;
        while (cur_.kind != Tok::End) {
            if (braces == 0 && cur_.pos != start && begins_item()) return;
            if (is_punct("{")) ++braces;
            else if (is_punct("}") && braces > 0) --braces;
            skip_document_token();
        }
    }

    // ----- 검사 모드 복구 ---------------------------------------------
    //
    // 복구 지점은 모든 블록의 문장, 각 선언, 그리고 module 및 import 선언이다.
    // advance()는 소비되었지만 아직 열려 있는 구분자를 groups_에 유지하므로,
    // 재동기화 시 깨진 구문이 어떤 그룹을 열어 둔 채 남겼는지 알 수 있다.
    // 건너뛴 텍스트는 복구할 수 없는 어휘 오류를 제외하면 다시 보고되지 않으며,
    // 포맷 리터럴 내부의 오류 뒤에 오는 것(렉서가 그 안에 있다)은 아무것도 검사하지 않는다.

    struct Nesting { std::size_t groups, braces; };
    Nesting nesting() const { return {groups_.size(), braces_}; }

    void track_group() {
        if (cur_.kind != Tok::Punct) return;
        const std::string& p = cur_.text;
        if (p == "(" || p == "[" || p == "#[" || p == "#![" || p == "{") {
            groups_ += p.back();
            if (p == "{") ++braces_;
        } else if (p == "}") {  // 중괄호 안에서 열린 채 남은 그룹도 닫는다
            if (braces_ == 0) return;
            groups_.resize(groups_.rfind('{'));
            --braces_;
        } else if ((p == ")" || p == "]") && !groups_.empty() && groups_.back() == (p == ")" ? '(' : '[')) {
            groups_.pop_back();
        }
    }

    // 위치마다 진단을 하나씩 소스 순서대로 유지하고, 한도에서 멈춘다.
    void record(const Diagnostic& d) {
        if (diagnostics_->empty() || diagnostics_->back().pos < d.pos) diagnostics_->push_back(d);
        if (diagnostics_->size() >= limit_ || lost_) throw Stop{};
    }

    void report(const Diagnostic& d) {
        record(d);
        const auto fault = lexer_.fault();
        if (fault != Lexer::Fault::None) {  // d는 어휘 진단이다: 잘못된 텍스트를 지나간다
            const std::size_t err_begin = lexer_.token_begin();
            if (!lexer_.resume()) throw Stop{};
            if (pieces_ && (fault == Lexer::Fault::String || fault == Lexer::Fault::Char)) {
                pieces_->push_back({err_begin, lexer_.offset(), formatting::Role::String});
            }
            skip_advance();
        }
        if (cur_.kind == Tok::End) throw Stop{};  // 이후 오류는 끝에 관한 것뿐일 것이다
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

    // 포맷 리터럴은 보간을 포함하여 하나의 토큰으로 건너뛴다.
    // 오류 복구 도중에는 보간 문자열 안의 진단도 모은 뒤 다음 토큰으로 진행한다. 다음 선언의 진단까지 얻기 위한 경로다.
    void skip_token() {
        if (cur_.kind == Tok::FormatStart) {
            try { checked_format_literal(); }
            catch (const Diagnostic& d) { record(d); }  // lost_가 설정되었다: 여기서 멈춘다
            cur_.kind = Tok::FormatStart;  // 오래된 보간 '}'가 아니다
        }
        skip_advance();
    }

    // 복구 중인 선언보다 더 오른쪽에 있지 않은 줄을 시작하는 선언 키워드는
    // '}'가 빠진 뒤 다음 선언을 시작할 가능성이 가장 높다.
    bool at_item_boundary() const {
        if (!begins_item() || cur_.pos.column > item_column_ || cur_.pos.line <= last_end_.line)
            return false;
        if (!is_word("async")) return true;
        // async 클로저는 줄바꿈 뒤에서 task 호출을 이어 갈 수 있다.
        Lexer lookahead = lexer_;
        try {
            const Token next = lookahead.next();
            return next.kind == Tok::Ident && next.text == "fn";
        } catch (const Diagnostic&) { return false; }
    }

    // 새 줄에서 바깥 선언과 같은 열이나 그 왼쪽에 fn, async fn, const가 나오면 현재 블록을
    // 닫을 중괄호가 있는지 확인한다. 리터럴과 주석 안의 중괄호는 세지 않는다. 같은 탐색에서
    // 만난 중첩 블록의 결과도 기록한다. 토큰을 건너뛰지 못하면 실제 파서가 진단하도록 맡긴다.
    bool block_can_close(Position opening) {
        if (const auto found = block_closures_.find(opening); found != block_closures_.end())
            return found->second;
        Parser scan(lexer_, cur_);
        std::vector<Position> pending{opening};
        try {
            while (scan.cur_.kind != Tok::End) {
                if (scan.is_punct("{")) pending.push_back(scan.cur_.pos);
                else if (scan.is_punct("}")) {
                    block_closures_.emplace(pending.back(), true);
                    pending.pop_back();
                    if (pending.empty()) return true;
                }
                scan.skip_document_token();
            }
        } catch (const Diagnostic&) { return true; }
        for (const Position pos : pending) block_closures_.emplace(pos, false);
        return false;
    }

    // 줄과 열은 복구 단서다. 닫는 중괄호가 있으면 지역 함수와 상수도 블록에 속한다.
    bool at_block_item_boundary(Position opening) {
        return at_item_boundary() &&
            (!(is_word("fn") || is_word("async") || is_word("constexpr") || is_word("const") || is_word("type")) || !block_can_close(opening));
    }

    // `inside`는 복구 중인 블록의 여는 중괄호 바로 뒤의 중첩 상태이다.
    void recover_statement(const Diagnostic& d, Nesting inside, Position opening) {
        const bool at_token = d.pos == cur_.pos;
        report(d);
        // ';' 없이 줄바꿈에서 끝난 문장은 다음 문장을 그대로 남겨 둔다.
        if (at_token && groups_.size() == inside.groups && cur_.pos.line > last_end_.line &&
            cur_.pos != resumed_) {
            resumed_ = cur_.pos;
        } else {
            sync_statement(d, inside, opening);
        }
        if (at_block_item_boundary(opening)) throw ItemBoundary{};
    }

    // 깨진 문장을 끝내는 ';'까지 건너뛰거나, 문장만 시작하는 단어, 블록의 '}' 또는
    // 다음 선언 직전까지 건너뛴다.  블록을 감싸는 그룹을 닫는 ')'나 ']'는
    // 블록에 '}'가 빠졌다는 신호이므로 바깥 문장의 복구 절차에 맡긴다.
    void sync_statement(const Diagnostic& d, Nesting inside, Position opening) {
        bool condition = false;  // 'if'나 'while' 뒤의 'let'은 조건에 속한다
        for (;;) {
            if (cur_.kind == Tok::End) throw Stop{};
            if (at_block_item_boundary(opening)) break;
            if (braces_ == inside.braces) {
                const bool own = groups_.size() > inside.groups;
                if (is_punct("}")) break;
                if (is_punct(";") && (!own || groups_.back() != '[')) { skip_advance(); break; }
                if ((is_word("let") && !condition) || is_word("var") || is_word("const") || is_word("return")) break;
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

    // skip_broken_item과 같이 선언의 첫 토큰에서 다시 시작하지만,
    // '}'가 빠져 그 안에 남겨진 선언에서도 멈춘다.
    void skip_item(const Lexer& saved, const Token& first) {
        lexer_ = saved;
        cur_ = first;
        groups_.clear();
        braces_ = 0;
        while (is_punct("#[")) {  // 속성 스택 전체가 깨진 항목에 속한다
            skip_advance();
            while (cur_.kind != Tok::End && !begins_item() && !is_punct("]")) skip_token();
            if (!is_punct("]")) return;
            skip_advance();
        }
        if (is_word("export")) skip_advance();
        if (is_word("async") || is_word("constexpr")) skip_advance();
        if (is_word("fn") || is_word("struct") || is_word("enum") || is_word("type") ||
            is_word("const") || is_word("concept") || is_word("impl")) skip_advance();
        while (cur_.kind != Tok::End && !(groups_.empty() ? begins_item() : at_item_boundary()))
            skip_token();
    }

    // 깨진 module 또는 import 선언은 그 ';'나 다음 import 또는 항목에서 끝난다.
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

    // 현재 중첩 수준에서 구조체 리터럴 `Name { ... }`이 시작될 수 있는지를
    // 저장하고 설정한 뒤 복원한다.  괄호로 감싸지 않은
    // 'if', 'match', 'while', 'for'의 머리 부분만 이를 금지하며, 구분자로 둘러싸인 모든 하위 표현식은
    // 다시 이를 허용한다.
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

    class SliceIndexScope {
    public:
        SliceIndexScope(Parser& parser, bool in_slice)
            : parser_(parser), saved_(parser.in_slice_index_) {
            parser_.in_slice_index_ = in_slice;
        }
        ~SliceIndexScope() { parser_.in_slice_index_ = saved_; }
        SliceIndexScope(const SliceIndexScope&) = delete;
        SliceIndexScope& operator=(const SliceIndexScope&) = delete;

    private:
        Parser& parser_;
        bool saved_;
    };

    // 재귀적 표현식 생성 규칙을 위한 RAII 중첩 카운터이다.
    // 중첩 한도를 넘으면 생성자에서 올린 깊이를 직접 되돌린다. 생성 중 예외가 나면 이 보호 객체의 소멸자는 호출되지 않는다.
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

    // ----- 토큰 도우미 ---------------------------------------------------

    void advance(bool split_digits = false, bool allow_unit_quote = false) {
        last_closed_brace_ = is_punct("}");
        last_end_ = lexer_.position();  // 소비 중인 토큰의 끝
        if (items_) last_item_token_end_ = lexer_.offset();
        if (diagnostics_) {
            Token next = lexer_.next(pieces_, split_digits, allow_unit_quote);  // 어휘 오류가 나면 소비한 토큰이 현재 토큰으로 남는다
            if (pieces_ && next.kind != Tok::End)
                pieces_->push_back({lexer_.token_begin(), lexer_.offset(),
                    (next.kind == Tok::String || next.kind == Tok::Char) ? formatting::Role::String : formatting::Role::Ordinary});
            track_group();
            cur_ = std::move(next);
            return;
        }
        if (!locations_) {
            cur_ = lexer_.next(pieces_, split_digits, allow_unit_quote);
            if (pieces_ && cur_.kind != Tok::End)
                pieces_->push_back({lexer_.token_begin(), lexer_.offset(),
                    (cur_.kind == Tok::String || cur_.kind == Tok::Char) ? formatting::Role::String : formatting::Role::Ordinary});
            return;
        }
        try { cur_ = lexer_.next(nullptr, split_digits, allow_unit_quote); }
        catch (const Diagnostic& d) {
            // 미리 보기가 미완성 입력에 도달하면 완전한 선언을 보존한다.
            cur_ = Token{Tok::End, d.pos, {}, false};
        }
    }

    void mark(formatting::Role role) {
        if (pieces_ && cur_.kind != Tok::End) pieces_->back().role = role;
    }

    void start_line(formatting::Before before) {
        if (pieces_ && cur_.kind != Tok::End) pieces_->back().before = before;
    }

    // 이스케이프, 보간, UCUM 트리비아를 포함한 리터럴 철자 전체를 유지한다.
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

    // 예약되지 않은 식별자를 소비한다.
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
        return expect_type_path("a coordinate frame name");
    }

    // 비어 있지 않은 제네릭 목록의 선택적 후행 ','를 소비한다; 그 뒤
    // 호출자가 닫는 '>'를 요구한다.
    void skip_trailing_comma() {
        if (is_punct(",")) advance();
    }

    // 제네릭 목록을 닫는 '>'를 요구한다.  여기서 '>=' 토큰은
    // '>'와 뒤따르는 '='(인접한 '='가 하나 더 있으면 '==')로 나뉘므로,
    // '>='가 단일 토큰이 된 지금도 `let p: Phi<str>=x;`가 계속 동작한다.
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
            last_closed_brace_ = false;  // 소비된 절반은 '>'이다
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

    std::string parse_dotted_name(std::string_view what, bool reexport = false, bool* selected = nullptr,
                                  Position* member = nullptr) {
        if (member) *member = cur_.pos;
        std::string name = expect_name(what);
        while (is_punct(".")) {
            advance();
            if (reexport && is_punct("{")) return name;
            if (selected && (is_punct("{") || is_punct("*"))) {
                *selected = true;
                return name;
            }
            if (member) *member = cur_.pos;
            name += "." + expect_name(what);
        }
        if (reexport) unexpected("'.{' followed by named re-exports");
        return name;
    }

    // ----- 선언 ----------------------------------------------------

    // `struct Name;` 또는 `struct Name { members }`를 파싱한다.  현재 토큰은
    // 'struct' 키워드이다(있다면 'export'는 이미 소비되었다).
    Structure parse_range_type(Position start) {
        advance(); // type
        Structure declaration;
        declaration.pos = cur_.pos;
        if (cur_.kind == Tok::Ident &&
            (cur_.text == "i8" || cur_.text == "i16" || cur_.text == "i64" || cur_.text == "u64" ||
             cur_.text == "usize" || cur_.text == "f32" || cur_.text == "char" || is_unsupported_primitive(cur_.text)))
            syntax_error(cur_.pos, "a range type name must be distinct from primitive types");
        declaration.name = expect_name("a range type name");
        expect_punct("=", "after the range type name");
        TypeExpr base = parse_type();
        if (is_word("in")) {
            advance();
            Expr interval = parse_expression();
            if (interval.kind != Expr::Kind::Range)
                syntax_error(interval.pos, "a range type requires bounds joined by '..' or '..='");
            declaration.range_type = RangeTypeDeclaration{std::move(base), std::move(interval)};
            const Position end = after_punctuation();
            expect_punct(";", "after a range type declaration");
            extent(declaration.pos, start, end);
        } else {
            declaration.type_alias = std::move(base);
            const Position end = after_punctuation();
            expect_punct(";", "after a type alias declaration");
            extent(declaration.pos, start, end);
        }
        return declaration;
    }

    Structure parse_structure(Position start, std::vector<Function>* associated = nullptr) {
        advance();  // 'struct'
        Structure structure;
        structure.pos = cur_.pos;
        if (cur_.kind == Tok::Ident &&
            (cur_.text == "i8" || cur_.text == "i16" || cur_.text == "i64" || cur_.text == "u64" ||
             cur_.text == "usize" || cur_.text == "f32" || cur_.text == "char" || is_unsupported_primitive(cur_.text))) {
            syntax_error(cur_.pos, "'" + cur_.text + "' names a primitive type "
                                   "and cannot be used as a struct name; choose another name");
        }
        structure.name = expect_name("a struct name");
        if (is_punct("<")) {
            if (!associated) syntax_error(cur_.pos, "a generic struct must be declared at module scope");
            mark(formatting::Role::GenericOpen);
            advance();
            const Position first_pos = cur_.pos;
            structure.type_parameter = FieldName{first_pos, expect_name("a struct type parameter")};
            while (is_punct(",")) {
                advance();
                if (is_punct(">") || is_punct(">>")) break;
                const Position next_pos = cur_.pos;
                FieldName extra{next_pos, expect_name("a struct type parameter")};
                if (extra.name == structure.type_parameter->name ||
                    std::ranges::any_of(structure.extra_type_parameters,
                                        [&](const FieldName& p) { return p.name == extra.name; })) {
                    syntax_error(next_pos, "duplicate struct type parameter '" + extra.name + "'");
                }
                structure.extra_type_parameters.push_back(std::move(extra));
            }
            expect_close_angle("to close the struct type parameter list");
        }
        if (is_punct(";")) {  // 표지 구조체
            structure.marker = true;
            extent(structure.pos, start, after_punctuation());
            advance();
            return structure;
        }
        if (is_punct("(")) {
            syntax_error(cur_.pos, "tuple structs are not supported; declare named fields "
                                   "as 'struct " + structure.name + " { name: T; }'");
        }
        if (const auto omitted = omitted_block()) {
            structure.omitted_body = omitted;
            extent(structure.pos, start, consume_omitted_block());
            return structure;
        }
        mark(formatting::Role::BlockOpen);
        expect_punct("{", "to open the struct body, or ';' for a marker struct");

        while (!is_punct("}")) {
            if (cur_.kind == Tok::End) {
                unexpected("'}' to close struct '" + structure.name + "'");
            }
            start_line(formatting::Before::Line);
            const Position member_start = cur_.pos;
            Function attr_target;
            StructAttributes member_attrs;
            bool has_member_attr = false;
            while (is_punct("#[")) {
                const Position attr_pos = cur_.pos;
                const std::size_t before = member_attrs.derives.size();
                function_attribute(attr_target, member_attrs);
                if (member_attrs.derives.size() > before) {
                    syntax_error(member_attrs.derives.front().pos, "#[derive(...)] is only allowed on struct declarations");
                }
                if (member_attrs.repr_c) {
                    syntax_error(*member_attrs.repr_pos, "#[repr(C)] is only allowed on struct declarations");
                }
                if (attr_target.is_test) {
                    syntax_error(attr_pos, "#[test] is not allowed on struct methods");
                }
                if (!attr_target.trace.verifies.empty()) {
                    syntax_error(attr_pos, "#[verifies] requires #[test] and is not allowed on struct methods");
                }
                if (attr_target.is_test_only &&
                    (!attr_target.trace.requirements.empty() || !attr_target.trace.controls.empty())) {
                    syntax_error(attr_pos, "#[test_only] cannot be combined with #[req] or #[risk_control]");
                }
                has_member_attr = true;
            }
            const bool exported = is_word("export");
            if (exported) advance();
            if (is_punct("~")) {
                if (has_member_attr) {
                    syntax_error(member_start, "function attributes are not allowed on destructors");
                }
                parse_destructor(structure);
                if (structure.type_parameter) {
                    structure.destructor->type_parameter = structure.type_parameter;
                    structure.destructor->extra_type_parameters = structure.extra_type_parameters;
                    structure.destructor->extra_type_bounds.assign(structure.extra_type_parameters.size(), std::nullopt);
                    structure.destructor->uses_receiver_type_parameter = true;
                    std::vector<TypeExpr> tp_args;
                    const auto tps = structure.all_type_parameters();
                    tp_args.reserve(tps.size());
                    for (const auto& tp : tps) {
                        tp_args.push_back(TypeExpr::named(tp.pos, tp.name));
                    }
                    structure.destructor->params.front().type =
                        TypeExpr::generic(structure.pos, structure.name, std::move(tp_args));
                }
                structure.destructor->exported = exported;
                continue;
            }
            if (associated && (is_word("fn") || is_word("async"))) {
                Function function = std::move(attr_target);
                function.exported = exported;
                function.is_async = is_word("async");
                function.associated_type = structure.name;
                if (structure.type_parameter) {
                    if (function.is_async)
                        syntax_error(cur_.pos, "a generic struct method must be synchronous in this prototype");
                    function.type_parameter = structure.type_parameter;
                    function.extra_type_parameters = structure.extra_type_parameters;
                    function.extra_type_bounds.assign(structure.extra_type_parameters.size(), std::nullopt);
                    function.uses_receiver_type_parameter = true;
                }
                if (function.is_async) advance();
                if (!is_word("fn")) unexpected("'fn' after 'async' in a struct");
                parse_function(member_start, function);
                associated->push_back(std::move(function));
                continue;
            }
            if (has_member_attr) {
                syntax_error(member_start, "function attributes are only allowed on methods");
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

    // `enum Name { variants }`를 구문 분석한다.  현재 토큰은 'enum'
    // 키워드다(있었다면 'export'는 이미 소비되었다).  변형과 필드 이름의 중복은
    // 여기서 검사하지 않으며, 그 규칙은 검사기가 맡는다.
    Structure parse_enum(Position start) {
        advance();  // 'enum'
        Structure enumeration;
        enumeration.pos = cur_.pos;
        if (cur_.kind == Tok::Ident &&
            (cur_.text == "i8" || cur_.text == "i16" || cur_.text == "i64" || cur_.text == "u64" ||
             cur_.text == "usize" || cur_.text == "f32" || cur_.text == "char" || is_unsupported_primitive(cur_.text))) {
            syntax_error(cur_.pos, "'" + cur_.text + "' names a primitive type "
                                   "and cannot be used as an enum name; choose another name");
        }
        enumeration.name = expect_name("an enum name");
        if (is_punct("<")) {
            mark(formatting::Role::GenericOpen);
            advance();
            const Position first_pos = cur_.pos;
            enumeration.type_parameter = FieldName{first_pos, expect_name("an enum type parameter")};
            while (is_punct(",")) {
                advance();
                if (is_punct(">") || is_punct(">>")) break;
                const Position next_pos = cur_.pos;
                FieldName extra{next_pos, expect_name("an enum type parameter")};
                if (extra.name == enumeration.type_parameter->name ||
                    std::ranges::any_of(enumeration.extra_type_parameters,
                                        [&](const FieldName& p) { return p.name == extra.name; })) {
                    syntax_error(next_pos, "duplicate enum type parameter '" + extra.name + "'");
                }
                enumeration.extra_type_parameters.push_back(std::move(extra));
            }
            expect_close_angle("to close the enum type parameter list");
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

    // `Name`, `Name(T, ...)` 또는 `Name { field: T, ... }` 변형 하나를 구문 분석한다.
    // 튜플 칸은 이름이 비어 있고 자기 타입 위치에 놓인 매개변수다.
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

    // 구조체 `structure` 안의 `~Name() { ... }`를 구문 분석한다.  현재 토큰은
    // '~'다.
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
        destructor.result = TypeExpr::unit_type(pos);
        destructor.params.push_back(Parameter{pos, "self", TypeExpr::named(pos, structure.name)});
        extent(pos, pos, parse_block(destructor.body, "destructor body"));
        structure.destructor = std::move(destructor);
    }

    // 현재 토큰은 'fn' 키워드다(있었다면 'export'는 이미 소비되었다).
    void parse_function(Position start, Function& function) {
        advance();  // 'fn'

        function.pos = cur_.pos;
        if (function.is_test && locations_ && cur_.kind == Tok::Ident && !is_reserved(cur_.text))
            locations_->incomplete_tests.emplace(
                cur_.pos, navigation::TestHeader{cur_.text, function.trace.verifies, function.trace.test_id});
        function.name = expect_name("a function name");
        if (!function.associated_type.empty()) {
            function.name = (function.associated_receiver_type.empty() ? function.associated_type
                                                                     : function.associated_receiver_type) +
                "::" + function.name;
        }
        if (is_punct("<") && !function.is_async) {
            if (function.uses_receiver_type_parameter)
                syntax_error(cur_.pos, "a generic struct method cannot declare an additional type parameter");
            const Position opening = cur_.pos;
            expect_punct("<", "to open the function type parameter");
            const Position parameter = cur_.pos;
            function.type_parameter = FieldName{parameter, expect_name("a function type parameter")};
            if (is_punct(":")) {
                advance();
                const Position bound = cur_.pos;
                std::string bname = expect_name("a function type bound");
                if (is_punct("::")) {
                    advance();
                    bname += "::" + expect_name("a concept name after '::'");
                }
                function.type_bound = FieldName{bound, std::move(bname)};
            }
            while (is_punct(",")) {
                advance();
                if (is_punct(">") || is_punct(">>")) break;
                const Position next_pos = cur_.pos;
                FieldName extra{next_pos, expect_name("a function type parameter")};
                if (extra.name == function.type_parameter->name ||
                    std::ranges::any_of(function.extra_type_parameters,
                                        [&](const FieldName& p) { return p.name == extra.name; })) {
                    syntax_error(next_pos, "duplicate function type parameter '" + extra.name + "'");
                }
                std::optional<FieldName> extra_bound;
                if (is_punct(":")) {
                    advance();
                    const Position bpos = cur_.pos;
                    std::string bname = expect_name("a function type bound");
                    if (is_punct("::")) {
                        advance();
                        bname += "::" + expect_name("a concept name after '::'");
                    }
                    extra_bound = FieldName{bpos, std::move(bname)};
                }
                function.extra_type_parameters.push_back(std::move(extra));
                function.extra_type_bounds.push_back(std::move(extra_bound));
            }
            expect_close_angle("after the function type parameter list");
            for (const auto& tp : function.all_type_parameters()) {
                if (!function.associated_type.empty() && tp.name == function.associated_type)
                    syntax_error(opening, "the type parameter cannot shadow the receiver type");
            }
        }

        expect_punct("(", "to open the parameter list");
        if (!is_punct(")")) {
            for (;;) {
                Parameter param;
                param.pos = cur_.pos;
                if (!function.associated_type.empty() && (is_word("self") || is_punct("&") || is_punct("&&"))) {
                    if (!function.params.empty()) syntax_error(param.pos, "a method receiver must be the first parameter");
                    bool is_ref = false;
                    bool is_mut = false;
                    if (is_punct("&")) {
                        mark(formatting::Role::Prefix);
                        advance();
                        is_ref = true;
                        if (is_word("mut")) {
                            is_mut = true;
                            advance();
                        }
                    }
                    if (!is_word("self")) syntax_error(param.pos, "a method receiver must be self, &self or &mut self");
                    name_at(param.pos);
                    param.name = "self";
                    TypeExpr recv_target;
                    if (!function.associated_receiver_type_args.empty()) {
                        recv_target = TypeExpr::generic(param.pos, function.associated_type,
                                                        function.associated_receiver_type_args);
                    } else if (function.uses_receiver_type_parameter && function.associated_receiver_type.empty()) {
                        std::vector<TypeExpr> tp_args;
                        const auto tps = function.all_type_parameters();
                        tp_args.reserve(tps.size());
                        for (const auto& tp : tps) {
                            tp_args.push_back(TypeExpr::named(tp.pos, tp.name));
                        }
                        recv_target = TypeExpr::generic(param.pos, function.associated_type, std::move(tp_args));
                    } else {
                        recv_target = TypeExpr::named(param.pos, function.associated_type);
                    }
                    param.type = is_ref
                        ? TypeExpr::ref(param.pos, std::move(recv_target), is_mut)
                        : std::move(recv_target);
                    advance();
                    if (is_punct("=")) syntax_error(cur_.pos, "a method receiver cannot have a default value");
                } else {
                    param.name = expect_name("a parameter name");
                    expect_punct(":", "followed by the parameter type");
                    param.type = parse_type();
                }
                function.params.push_back(std::move(param));
                if (is_punct("=")) {
                    if (function.defaults.empty()) function.defaults.resize(function.params.size() - 1);
                    advance();
                    LiteralScope scope(*this, true);
                    Expr value = parse_expression();
                    auto context = std::make_shared<Function>();
                    const Parameter& declared = function.params.back();
                    context->name = "default for parameter `" + declared.name + "` of `" + function.name + "`";
                    context->pos = value.pos;
                    context->result = declared.type;
                    context->parameter_default = true;
                    Statement tail{Statement::Kind::Tail, value.pos, {}, {}, {}};
                    tail.values.push_back(std::move(value));
                    context->body.push_back(std::move(tail));
                    function.defaults.push_back(std::move(context));
                } else if (!function.defaults.empty()) {
                    function.defaults.emplace_back();
                }
                if (!is_punct(",")) break;
                advance();
                if (is_punct(")")) break;  // 선택적 후행 쉼표
            }
        }
        expect_punct(")", "to close the parameter list");

        if (is_punct("->")) {
            advance();
            function.result = parse_type();
        } else {
            function.result = TypeExpr::unit_type(function.pos);
        }

        while (is_word("pre") || is_word("post")) {
            function.contracts.push_back(parse_contract());
        }

        if (function.type_parameter && !function.associated_type.empty() && !function.has_receiver())
            syntax_error(function.uses_receiver_type_parameter ? function.pos : function.type_parameter->pos,
                         "a generic method requires a receiver");
        if (const auto omitted = omitted_block()) {
            function.omitted_body = omitted;
            extent(function.pos, start, consume_omitted_block());
        } else {
            extent(function.pos, start, parse_block(function.body, "function body"));
        }
        if (function.is_test && locations_) locations_->incomplete_tests.erase(function.pos);
    }

    // 문서 모드에서 허용한 본문 전체의 생략만 위치를 AST에 남겨 빈 본문과 구별한다.
    // 다른 위치의 점 세 개는 일반 구문 분석 경로에서 처리한다.
    std::optional<Position> omitted_block() const {
        if (!doc_omissions_ || !is_punct("{")) return std::nullopt;
        return omission_after_open(lexer_);
    }

    // 복사한 렉서에서 붙어 있는 '..'와 '.' 뒤에 바로 닫는 토큰이 있는지 확인한다.
    // 미리 보기는 실제 파서의 위치나 오류 복구 상태에 영향을 주지 않는다.
    static std::optional<Position> omission_after_open(Lexer probe) {
        try {
            const Token prefix = probe.next();
            if (prefix.kind != Tok::Punct || prefix.text != "..") return std::nullopt;
            const Token dot = probe.next();
            if (dot.kind != Tok::Punct || dot.text != "." || dot.spaced) return std::nullopt;
            const Token close = probe.next();
            if (close.kind == Tok::Punct && close.text == "}") return prefix.pos;
        } catch (const Diagnostic&) {
            // 실제 파서가 렉서 오류를 보고하고 복구를 처리한다.
        }
        return std::nullopt;
    }

    Position consume_omitted_block() {
        advance(); // {
        advance(); // ..
        advance(); // .
        const Position end = after_punctuation();
        advance(); // }
        return end;
    }

    // `pre(expr)`, `post(expr)` 또는 `post(name: expr)` 절 하나를 구문 분석한다.  현재
    // 토큰은 문맥 키워드 'pre' / 'post'다.
    Contract parse_contract() {
        Contract contract;
        contract.kind = cur_.text == "pre" ? Contract::Kind::Pre : Contract::Kind::Post;
        contract.pos = cur_.pos;
        const bool is_post = contract.kind == Contract::Kind::Post;
        mark(formatting::Role::Contract);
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

    // cur_ 다음 토큰이 단일 ':'('::'가 아님)인지 알려 주며, 입력을 소비하지 않도록
    // 렉서 사본으로 그 토큰을 어휘 분석한다.  cur_가 식별자일 때,
    // 즉 렉서가 일반 토큰 모드에 있을 때만 유효하다.
    bool next_is_single_colon() const {
        Lexer probe = lexer_;
        const Token next = probe.next();
        return next.kind == Tok::Punct && next.text == ":";
    }

    Position parse_block(std::vector<Statement>& body, std::string_view what) {
        LiteralScope scope(*this, true);
        const Position opening = cur_.pos;
        mark(formatting::Role::BlockOpen);
        expect_punct("{", "to open the " + std::string(what));
        const Nesting inside = nesting();
        while (!is_punct("}")) {
            try {
                if (cur_.kind == Tok::End) {
                    unexpected("'}' to close the " + std::string(what));
                }
                if (!probe_ && (is_word("fn") || is_word("async") || is_word("constexpr") || is_word("type")) &&
                    at_block_item_boundary(opening))
                    unexpected("'}' to close the " + std::string(what));
                start_line(formatting::Before::Line);
                if (is_punct(";")) {  // 빈 문장
                    advance();
                    continue;
                }
                if (parse_statement(body)) break;  // 꼬리 식이 블록을 끝낸다
            } catch (const Diagnostic& d) {
                if (!diagnostics_) throw;
                recover_statement(d, inside, opening);
            }
        }
        const Position end = after_punctuation();
        if (locations_)
            for (const Statement& st : body)
                if (st.kind == Statement::Kind::LocalStructure) locations_->local_type_ends.emplace(st.pos, cur_.pos);
        mark(formatting::Role::BlockClose);
        advance();  // '}'
        return end;
    }

    // `#[allow(plaintext, risk = "...", phi = "...", reason = "...")]` 속성을 구문 분석한다.
    PlaintextAllow parse_plaintext_allow() {
        PlaintextAllow allow;
        allow.pos = cur_.pos;
        advance();  // '#['
        if (!is_word("allow")) unexpected("'allow' attribute");
        advance();
        expect_punct("(", "after 'allow'");
        if (!is_word("plaintext"))
            syntax_error(cur_.pos, "unsupported #[allow(...)] target; only 'plaintext' is supported");
        advance();
        while (is_punct(",")) {
            advance();
            if (is_punct(")")) break;
            const Position key_pos = cur_.pos;
            const std::string key = expect_name("an allow attribute key ('risk', 'phi' or 'reason')");
            expect_punct("=", "after '" + key + "' in #[allow(plaintext, ...)]");
            if (cur_.kind != Tok::String)
                unexpected("a string literal after '" + key + " ='");
            std::string val = cur_.text;
            advance();
            if (key == "risk") {
                if (allow.has_risk) syntax_error(key_pos, "duplicate 'risk' in #[allow(plaintext, ...)]");
                allow.has_risk = true;
                allow.risk = std::move(val);
            } else if (key == "phi") {
                if (allow.has_phi) syntax_error(key_pos, "duplicate 'phi' in #[allow(plaintext, ...)]");
                allow.has_phi = true;
                allow.phi = std::move(val);
            } else if (key == "reason") {
                if (allow.has_reason) syntax_error(key_pos, "duplicate 'reason' in #[allow(plaintext, ...)]");
                allow.has_reason = true;
                allow.reason = std::move(val);
            } else {
                syntax_error(key_pos, "unknown key '" + key + "' in #[allow(plaintext, ...)]; expected 'risk', 'phi' or 'reason'");
            }
        }
        expect_punct(")", "to close #[allow(...)]");
        expect_punct("]", "to close the allow attribute");
        start_line(formatting::Before::Line);
        return allow;
    }

    // `#[safety("...")] unsafe { ... }` 또는 `unsafe { ... }` 블록을 구문 분석한다.
    Expr parse_unsafe_block(std::optional<std::string> rationale, Position start_pos) {
        if (!is_word("unsafe")) unexpected("'unsafe' block after #[safety(...)]");
        advance();  // 'unsafe'
        Expr block = parse_block_expr("unsafe block");
        block.pos = start_pos;
        block.is_unsafe = true;
        if (rationale) block.safety_rationale = std::move(*rationale);
        return block;
    }

    Expr parse_safety_unsafe() {
        const Position start_pos = cur_.pos;
        advance();  // '#['
        if (!is_word("safety")) unexpected("'safety' attribute");
        advance();
        expect_punct("(", "after 'safety'");
        if (cur_.kind != Tok::String) unexpected("a string literal rationale in #[safety(\"...\")]");
        std::string rationale = cur_.text;
        advance();
        expect_punct(")", "to close #[safety(...)]");
        expect_punct("]", "to close the safety attribute");
        start_line(formatting::Before::Line);
        return parse_unsafe_block(std::move(rationale), start_pos);
    }

    std::string peek_attribute_name() const {
        if (!is_punct("#[")) return {};
        Lexer probe = lexer_;
        try {
            const Token next = probe.next();
            if (next.kind == Tok::Ident) return next.text;
        } catch (const Diagnostic&) {
        }
        return {};
    }

    std::int64_t parse_bounded_loop_attr() {
        advance(); // '#['
        if (!is_word("bounded")) unexpected("'bounded' attribute");
        advance();
        expect_punct("(", "after 'bounded'");
        if (cur_.kind != Tok::Number || cur_.text.find('.') != std::string::npos)
            unexpected("a positive integer iteration bound in #[bounded(N)]");
        std::int64_t bound = 0;
        const char* begin = cur_.text.data();
        const char* end = begin + cur_.text.size();
        const auto [ptr, ec] = std::from_chars(begin, end, bound);
        if (ec != std::errc{} || ptr != end) {
            syntax_error(cur_.pos, "invalid integer bound in #[bounded(N)]");
        }
        if (bound <= 0) syntax_error(cur_.pos, "#[bounded(N)] requires a positive integer bound (> 0)");
        advance();
        expect_punct(")", "to close #[bounded(N)]");
        expect_punct("]", "to close the bounded attribute");
        start_line(formatting::Before::Line);
        return bound;
    }

    // 구문 분석한 문장이 꼬리 식이었으면 true를 반환한다.
    bool parse_statement(std::vector<Statement>& body, bool cell = false) {
        Statement stmt;
        stmt.pos = cur_.pos;
        if (is_punct("#[") && peek_attribute_name() == "allow") {
            stmt.plaintext_allow = parse_plaintext_allow();
            stmt.pos = cur_.pos;
        }
        if (is_punct("#[") && peek_attribute_name() == "bounded") {
            const Position attr_pos = cur_.pos;
            const std::int64_t bound = parse_bounded_loop_attr();
            if (!is_word("while") && !is_word("loop") && !is_word("for")) {
                syntax_error(cur_.pos, "#[bounded(N)] may only be applied to a 'while', 'loop', or 'for' statement");
            }
            Expr loop_expr = parse_expression();
            if (loop_expr.kind != Expr::Kind::While && loop_expr.kind != Expr::Kind::WhileLet &&
                loop_expr.kind != Expr::Kind::Loop &&
                (loop_expr.kind != Expr::Kind::For || loop_expr.for_await.has_value())) {
                syntax_error(attr_pos, "#[bounded(N)] may only be applied to a 'while', 'loop', or 'for' statement");
            }
            loop_expr.loop_bound = bound;
            stmt.kind = Statement::Kind::Expression;
            stmt.pos = attr_pos;
            stmt.values.push_back(std::move(loop_expr));
            if (is_punct(";")) advance();
            body.push_back(std::move(stmt));
            return false;
        }

        if (!cell && (is_word("fn") || is_word("constexpr") || local_async_function())) {
            DepthGuard guard(*this, stmt.pos);
            auto function = std::make_shared<Function>();
            function->local = true;
            function->is_async = is_word("async");
            function->is_constexpr = is_word("constexpr");
            if (function->is_async || function->is_constexpr) {
                advance();
                if (!is_word("fn")) unexpected("'fn' after the function qualifier");
            }
            parse_function(stmt.pos, *function);
            stmt.kind = Statement::Kind::LocalFunction;
            stmt.pos = function->pos;
            stmt.function = std::move(function);
            body.push_back(std::move(stmt));
            return false;
        }

        if (!cell && (is_word("type") || (is_word("struct") && block_structure_form()))) {
            Structure structure = is_word("type") ? parse_range_type(stmt.pos) : parse_structure(stmt.pos);
            stmt.kind = Statement::Kind::LocalStructure;
            stmt.pos = structure.pos;
            stmt.name = std::move(structure.name);
            stmt.omitted_structure_body = structure.omitted_body;
            stmt.range_type = std::move(structure.range_type);
            stmt.type_alias = std::move(structure.type_alias);
            body.push_back(std::move(stmt));
            return false;
        }

        if (is_word("const")) {
            if (cell) syntax_error(cur_.pos, "const requires a block");
            stmt.kind = Statement::Kind::Let;
            stmt.is_const = true;
            advance();
            const Position name_pos = cur_.pos;
            stmt.name = expect_name("the constant name");
            if (locations_) locations_->names.emplace(stmt.pos, name_pos);
            expect_punct(":", "before the constant type");
            stmt.annotation = parse_type();
            expect_punct("=", "to initialise the constant");
            stmt.values.push_back(parse_expression());
            expect_punct(";", "after the constant declaration");
            body.push_back(std::move(stmt));
            return false;
        }

        if (is_word("let") || is_word("var")) {
            const std::string keyword = cur_.text;
            stmt.is_mutable = keyword == "var";
            advance();
            std::vector<Pattern> patterns = parse_alternatives();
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
                // 초기화 식 뒤에야 조건 머리 규칙이 적용되는지 알 수 있다.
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
                stmt.name_pos = first.pos;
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
            stmt.values = parse_return().args;
            if (!is_punct("}") && !(cell && cur_.kind == Tok::End))
                expect_punct(";", "after the return statement");
            body.push_back(std::move(stmt));
            return false;
        }

        const bool starts_with_if = is_word("if");
        const bool starts_with_match = is_word("match");
        const bool starts_with_while = is_word("while");
        const bool starts_with_for = is_word("for");
        const bool starts_with_loop = is_word("loop");
        const bool starts_with_brace = is_punct("{");
        const bool starts_with_unsafe =
            is_word("unsafe") || (is_punct("#[") && peek_attribute_name() == "safety");
        const bool starts_with_future = async_move_start();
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
        // 단독 'if', 'match', 'while', 'for', 'loop' 또는 블록은 다음 문장 앞에 ';'가
        // 필요 없지만, 거기에 아무것도(후위, 연산자, 캐스트) 적용되지 않았을
        // 때만 그렇다.
        if ((starts_with_if && (stmt.values.front().kind == Expr::Kind::If ||
                                stmt.values.front().kind == Expr::Kind::IfLet)) ||
            (starts_with_match && stmt.values.front().kind == Expr::Kind::Match) ||
            (starts_with_while && (stmt.values.front().kind == Expr::Kind::While ||
                                   stmt.values.front().kind == Expr::Kind::WhileLet)) ||
            (starts_with_for && stmt.values.front().kind == Expr::Kind::For) ||
            (starts_with_loop && stmt.values.front().kind == Expr::Kind::Loop) ||
            ((starts_with_brace || starts_with_unsafe) && stmt.values.front().kind == Expr::Kind::Block) ||
            (starts_with_future && stmt.values.front().kind == Expr::Kind::AsyncMove)) {
            stmt.kind = Statement::Kind::Expression;
            body.push_back(std::move(stmt));
            return false;
        }
        unexpected("';' after the expression, or '}' if it is the final value");
    }

    // 블록의 구조체 항목은 표지 타입과 문서의 생략된 본문만 지원한다. 다른 형태를
    // 여기서 소비하면 실제 구문 오류의 위치가 구조체 파싱 경로로 옮겨 간다.
    bool block_structure_form() const {
        Lexer probe = lexer_;
        if (probe.next().kind != Tok::Ident) return false;
        const Token suffix = probe.next();
        return suffix.kind == Tok::Punct &&
            (suffix.text == ";" || (doc_omissions_ && suffix.text == "{" && omission_after_open(probe)));
    }

    bool local_async_function() const {
        if (!is_word("async")) return false;
        Lexer probe = lexer_;
        const Token token = probe.next();
        return token.kind == Tok::Ident && token.text == "fn";
    }

    // ----- 타입 -----------------------------------------------------------

    // 단순한 이름에 대한 'as' 뒤의 '<'는 값 비교일 수도 있다.
    // 비교를 소비하지 않고 구분된 타입 인수를 인식한다.
    bool single_type_cast_argument() const {
        Lexer probe = lexer_;
        const Token first = probe.next();
        if (first.kind != Tok::Ident) return first.kind == Tok::Punct &&
            (first.text == "&" || first.text == "[" || first.text == "(");
        Token after = probe.next();
        while (after.kind == Tok::Punct && after.text == "::") {
            if (probe.next().kind != Tok::Ident) return false;
            after = probe.next();
        }
        if ((first.text == "f64" || first.text == "f32" || first.text == "i32" || first.text == "i64") && after.kind == Tok::Punct && after.text == "[") {
            int brackets = 1;
            while (brackets && after.kind != Tok::End) {
                after = probe.next(nullptr, true, true);
                if (after.kind == Tok::Punct && after.text == "[") ++brackets;
                if (after.kind == Tok::Punct && after.text == "]") --brackets;
            }
            if (after.kind == Tok::End) return false;
            after = probe.next();
        }
        while (after.kind == Tok::Punct && (after.text == "?" || after.text == "??")) after = probe.next();
        if (after.kind == Tok::Punct && after.text == ",") after = probe.next();
        return after.kind == Tok::Punct && (after.text == ">" || after.text == ">=" || after.text == "<");
    }

    TypeExpr parse_type(bool in_cast = false) {
        TypeExpr type = parse_type_atom(in_cast);
        if (in_cast) return type; // 'x as T?' means '(x as T)?'.
        if (!is_punct("?") && !is_punct("??")) return type;
        int max_nesting = type.bracket_nesting_depth();
        while (is_punct("?") || is_punct("??")) {
            for (std::size_t i = 0; i < cur_.text.size(); ++i) {
                if (++max_nesting > kMaxNesting) syntax_error(cur_.pos, "optional type nesting is too deep");
                const Position inner_pos = type.pos;
                type = TypeExpr::optional(inner_pos, std::move(type));
            }
            mark(formatting::Role::OptionalTypeSuffix);
            advance();
        }
        return type;
    }

    TypeExpr parse_type_atom(bool in_cast) {
        const Position pos = cur_.pos;

        if (is_punct("*")) {
            mark(formatting::Role::Prefix);
            advance();
            bool is_mut = false;
            if (is_word("const")) { is_mut = false; advance(); }
            else if (is_word("mut")) { is_mut = true; advance(); }
            else unexpected("'const' or 'mut' after '*' in raw pointer type");
            TypeExpr inner = parse_type_atom(in_cast);
            return TypeExpr::raw_ptr(pos, std::move(inner), is_mut);
        }

        if (is_punct("(")) {
            DepthGuard guard(*this, pos);
            mark(formatting::Role::GroupOpen);
            advance();
            if (is_punct(")")) {
                advance();
                return TypeExpr::unit_type(pos);
            }
            std::vector<TypeExpr> elems;
            elems.push_back(parse_type());
            while (is_punct(",")) {
                advance();
                if (is_punct(")")) break;
                elems.push_back(parse_type());
            }
            expect_punct(")", "to close the tuple type");
            return TypeExpr::tuple(pos, std::move(elems));
        }

        if (is_punct("&")) {
            mark(formatting::Role::Prefix);
            advance();
            const bool is_mut = is_word("mut");
            if (is_mut) advance();
            if (is_punct("[")) {
                DepthGuard guard(*this, pos);
                advance();  // '['
                if (is_punct("]")) {
                    unexpected(is_mut ? "an element type in the slice type &mut [T]"
                                      : "an element type in the slice type &[T]");
                }
                TypeExpr element = parse_type();
                if (is_punct(";")) {
                    advance();
                    std::string length = expect_array_length("array type");
                    expect_punct("]", "to close the array type");
                    return TypeExpr::ref(pos, TypeExpr::array(pos, std::move(element), std::move(length)), is_mut);
                }
                expect_punct("]", "to close the slice type");
                return TypeExpr::slice(pos, std::move(element), is_mut);
            }
            if (is_mut) {
                if (cur_.kind == Tok::Ident && is_live_handle_name(cur_.text) && !next_is_path_separator()) {
                    const Position hpos = cur_.pos;
                    std::string hname = cur_.text;
                    advance();
                    return TypeExpr::ref(pos, TypeExpr::named(hpos, std::move(hname)), true);
                }
                DepthGuard guard(*this, pos);
                TypeExpr referent = parse_type_atom(in_cast);
                return TypeExpr::ref(pos, std::move(referent), true);
            }
            Lexer after_name = lexer_;
            if (is_word("Cell") || (is_word("Arc") && after_name.next().text == "<")) {
                const std::string name = cur_.text;
                DepthGuard guard(*this, pos);
                TypeExpr referent = parse_type_atom(in_cast);
                if (referent.kind != TypeExpr::Kind::Generic || referent.base != name)
                    unexpected("a type argument after '&" + name + "'");
                return TypeExpr::ref(pos, std::move(referent), false);
            }
            if (is_word("str")) {
                const Position spos = cur_.pos;
                advance();
                return TypeExpr::ref(pos, TypeExpr::named(spos, "str"), false);
            }
            if (cur_.kind == Tok::Ident && is_live_handle_name(cur_.text) && !next_is_path_separator())
                unexpected("'str' after '&', or '&mut' for a binary I/O resource");
            DepthGuard guard(*this, pos);
            TypeExpr referent = parse_type_atom(in_cast);
            return TypeExpr::ref(pos, std::move(referent), false);
        }
        if (is_word("fn")) {
            DepthGuard guard(*this, pos);
            advance();
            expect_punct("(", "after 'fn' in a function pointer type");
            std::vector<TypeExpr> params;
            if (!is_punct(")")) {
                params.push_back(parse_type());
                while (is_punct(",")) {
                    advance();
                    if (is_punct(")")) break;
                    params.push_back(parse_type());
                }
            }
            expect_punct(")", "to close function pointer parameter types");
            TypeExpr ret = TypeExpr::unit_type(pos);
            if (is_punct("->")) {
                advance();
                ret = parse_type(in_cast);
            }
            return TypeExpr::fn_ptr(pos, std::move(params), std::move(ret));
        }
        if (is_punct("[")) {
            DepthGuard guard(*this, pos);
            advance();  // '['
            if (is_punct("]")) unexpected("an element type in the array type [T; N]");
            TypeExpr element = parse_type();
            if (is_punct("]")) {
                syntax_error(cur_.pos, "slice types are not supported in this prototype; "
                                       "write a fixed array type such as [i32; 3]");
            }
            expect_punct(";", "between the array element type and its length, e.g. [i32; 3]");
            std::string length = expect_array_length("array type");
            expect_punct("]", "to close the array type");
            return TypeExpr::array(pos, std::move(element), std::move(length));
        }
        if (cur_.kind != Tok::Ident) unexpected("a type");

        const std::string name = cur_.text;
        // `한정자::이름`은 타입 단어보다 먼저 본다. 모듈 이름의 마지막 성분은 `i32`, `Range`, `u32`처럼
        // 내장 타입 철자여도 되므로, 예약어와 내장 이름공간(`task::Priority` 등)이 아니면 모듈 경로다.
        if (next_is_path_separator() && !is_reserved(name) && !is_builtin_namespace(name)) {
            return parse_named_type(in_cast);
        } else if (name == "f64" || name == "f32" || name == "i32" || name == "i64") {
            advance();
            if (is_punct("[")) return TypeExpr::quantity(pos, name, parse_unit());
            return TypeExpr::named(pos, name);
        } else if (name == "void") {
            advance();
            return TypeExpr::unit_type(pos);
        } else if (name == "i8" || name == "i16" || name == "u8" || name == "u16" || name == "u32" ||
                   name == "u64" || name == "usize" || name == "str" || name == "String" ||
                   name == "PatientId" || name == "bool" || name == "char" || name == "RoundingMode") {
            advance();
            if ((name == "i8" || name == "i16" || name == "u8" || name == "u16" || name == "u32" ||
                 name == "u64" || name == "usize" || name == "bool" || name == "char" ||
                 name == "RoundingMode") && is_punct("[")) {
                syntax_error(cur_.pos, "unit annotations in this prototype require f64[unit], f32[unit], i32[unit] or i64[unit]");
            }
            return TypeExpr::named(pos, name);
        } else if (name == "Point3") {
            advance();
            expect_punct("<", "after Point3 (write Point3<Lps> or Point3<Ras>)");
            const Position frame_pos = cur_.pos;
            std::string frame = expect_frame();
            skip_trailing_comma();
            expect_close_angle("to close the Point3 frame argument");
            return TypeExpr::generic(pos, "Point3", {TypeExpr::named(frame_pos, std::move(frame))});
        } else if (name == "Phi") {
            advance();
            expect_punct("<", "after Phi (write Phi<T>)");
            TypeExpr inner = parse_type();
            if (inner.kind == TypeExpr::Kind::Unit) syntax_error(inner.pos, "Phi<T> cannot wrap void");
            if (inner.kind == TypeExpr::Kind::Generic && inner.base == "Phi")
                syntax_error(inner.pos, "nested Phi<Phi<...>> is not allowed");
            skip_trailing_comma();
            expect_close_angle("to close Phi<T>");
            return TypeExpr::generic(pos, "Phi", {std::move(inner)});
        } else if (name == "Affine") {
            advance();
            expect_punct("<", "after Affine (write Affine<Ras,Lps>)");
            const Position from_pos = cur_.pos;
            std::string from = expect_frame();
            expect_punct(",", "between the Affine frame arguments");
            const Position to_pos = cur_.pos;
            std::string to = expect_frame();
            skip_trailing_comma();
            expect_close_angle("to close the Affine frame arguments");
            return TypeExpr::generic(pos, "Affine", {
                TypeExpr::named(from_pos, std::move(from)),
                TypeExpr::named(to_pos, std::move(to)),
            });
        } else if (name == "Channel" || name == "Range" || name == "Cell" || name == "Vec" || name == "Option" || name == "Arc") {
            advance();
            if (is_punct("<") && (name == "Channel" || !in_cast || single_type_cast_argument())) {
                DepthGuard guard(*this, pos);
                mark(formatting::Role::GenericOpen);
                advance();  // '<'
                if (is_punct(">") || is_punct(">=")) unexpected("an element type in " + name + "<T>");
                TypeExpr element = parse_type();
                skip_trailing_comma();
                expect_close_angle("to close the " + name + " element type");
                return TypeExpr::generic(pos, name, {std::move(element)});
            }
            if (name != "Channel" && locations_) {
                locations_->type_names.push_back(FieldName{pos, name});
            }
            return TypeExpr::named(pos, name);
        } else if (name == "Result") {
            advance();
            if (is_punct("<") && (!in_cast || single_type_cast_argument())) {
                DepthGuard guard(*this, pos);
                mark(formatting::Role::GenericOpen);
                advance();
                std::vector<TypeExpr> args;
                args.push_back(parse_type());
                if (is_punct(",")) {
                    advance();
                    if (!is_punct(">") && !is_punct(">=")) {
                        args.push_back(parse_type());
                        skip_trailing_comma();
                    }
                }
                expect_close_angle("to close the Result type");
                return TypeExpr::generic(pos, "Result", std::move(args));
            }
            if (locations_) {
                locations_->type_names.push_back(FieldName{pos, name});
            }
            return TypeExpr::named(pos, name);
        } else if (name == "task") {
            advance();
            std::string full_name = name;
            if (is_punct("::")) {
                advance();
                full_name += "::" + expect_name("a type name after 'task::'");
            }
            return TypeExpr::named(pos, std::move(full_name));
        } else if (name == "Self" && next_is_path_separator()) {
            advance();
            advance();
            return TypeExpr::named(pos, "Self::" + expect_name("an associated type name after 'Self::'"));
        } else if (is_reserved(name) || is_unsupported_primitive(name)) {
            syntax_error(pos, "unsupported type '" + name + "'; supported types are i8, i16, i32, i32[unit], i64, u8, u16, u32, u64, usize, f64, "
                              "f64[unit], &str, str, String, void, bool, char, PatientId, "
                              "Point3<Frame>, Affine<From,To>, Phi<str>, Channel<i32>, Range<i32>, AtomicI32, "
                              "[T; N] and struct names");
        } else {
            return parse_named_type(in_cast);
        }
    }

    // cur_ 다음 토큰이 '::'인지 입력을 소비하지 않고 알려 준다. cur_가 식별자일 때만 유효하다.
    bool next_is_path_separator() const {
        Lexer probe = lexer_;
        const Token next = probe.next();
        return next.kind == Tok::Punct && next.text == "::";
    }

    // 사용자 정의 구조체 또는 열거형 이름이며, 검사기가 해석한다. `한정자::이름`은 이 파일이 직접
    // 가져온 모듈의 공개 타입이다. 편집기 탐색은 마지막 이름 토큰의 범위를 따로 수집한다.
    std::string expect_type_path(std::string_view context) {
        Position name_pos = cur_.pos;
        std::string path = expect_name(context);
        if (is_punct("::")) {
            advance();  // '::'
            name_pos = cur_.pos;
            path += "::" + expect_name("a type name after '" + path + "::'");
            if (is_punct("::")) {
                syntax_error(cur_.pos, "a type path is written Type or module::Type; longer "
                                       "paths are not supported");
            }
        }
        if (locations_) locations_->type_names.push_back(FieldName{name_pos, path});
        return path;
    }

    TypeExpr parse_named_type(bool in_cast, std::string_view context = "a type name") {
        const Position pos = cur_.pos;
        std::string path = expect_type_path(context);
        if (is_punct("[")) {
            syntax_error(cur_.pos, "unit annotations in this prototype require f64[unit], f32[unit], i32[unit] or i64[unit]");
        }
        if (is_punct("<") && (!in_cast || single_type_cast_argument())) {
            DepthGuard guard(*this, pos);
            mark(formatting::Role::GenericOpen);
            advance();
            std::vector<TypeExpr> args;
            if (path == "Kcd" && cur_.kind == Tok::Number) {
                const Position ed_pos = cur_.pos;
                args.push_back(TypeExpr::named(ed_pos, expect_kcd_edition()));
            } else {
                args.push_back(parse_type());
            }
            while (is_punct(",")) {
                advance();
                if (is_punct(">") || is_punct(">>")) break;
                args.push_back(parse_type());
            }
            expect_close_angle("to close the generic type arguments");
            return TypeExpr::generic(pos, std::move(path), std::move(args));
        }
        return TypeExpr::named(pos, std::move(path));
    }

    std::string expect_kcd_edition() {
        if (cur_.kind != Tok::Number || !std::ranges::all_of(cur_.text, is_digit))
            unexpected("a decimal KCD edition");
        std::string edition = cur_.text;
        advance();
        return edition;
    }

    // 검사기가 구문 분석 후 범위를 검증한다.
    std::string expect_array_length(std::string_view what) {
        if (cur_.kind != Tok::Number || !std::all_of(cur_.text.begin(), cur_.text.end(), is_digit)) {
            unexpected("a nonnegative decimal length for the " + std::string(what));
        }
        std::string length = cur_.text;
        advance();
        return length;
    }

    // `[ ... ]`를 구문 분석하고 공백을 뺀 단위 텍스트를 반환한다.  공백으로만
    // 구분된 인접 기호는 공백 하나를 유지하므로, 예를 들어
    // `[m L]`이 `mL`로 조용히 읽히는 일은 없다.
    // 단위 안에서 읽은 여러 토큰을 한 서식 조각으로 묶어 단위 기호와 연산자 사이의 원래 표기를 보존한다.
    std::string parse_unit() {
        const auto count = pieces_ ? pieces_->size() : 0;
        const Position open = cur_.pos;
        advance(true); // 단위 안의 점은 소수점이 아니라 인자 구분자다.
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
                // 단위 대괄호 안의 [degF] 같은 대괄호 UCUM 원자:
                // 정확히 '[' name ']'이며 안쪽 어디에도 공백이나 주석이 없어야 하므로,
                // `[ degF]`나 `[deg F]`가 [degF]로 읽히는 일은 없다.
                if (previous_was_word && cur_.spaced) text += ' ';
                advance(true);  // 안쪽 '['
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
                std::string full_name = cur_.text;
                advance(true, true);  // 이름 (UCUM [hnsf'U] 아포스트로피 허용)
                if (is_punct("'")) {
                    if (cur_.spaced) {
                        syntax_error(cur_.pos, "whitespace is not allowed inside a bracketed "
                                               "unit name; write it exactly, e.g. [degF]");
                    }
                    full_name += '\'';
                    advance(true, false);
                    if (cur_.kind == Tok::End) {
                        syntax_error(open, "unterminated unit; close it with ']'");
                    }
                    if (cur_.kind != Tok::Ident) {
                        syntax_error(cur_.pos, "expected a UCUM unit identifier after ''' inside '[' ... ']'");
                    }
                    if (cur_.spaced) {
                        syntax_error(cur_.pos, "whitespace is not allowed inside the bracketed "
                                               "unit name '[" + full_name.substr(0, 24) + "]'; write it exactly, "
                                               "e.g. [degF]");
                    }
                    full_name += cur_.text;
                    advance(true, false);
                }
                const std::string name = full_name.substr(0, 24);  // 메시지용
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
                // 아래의 공통 전진이 안쪽 ']'를 소비한다.
            } else if (cur_.kind == Tok::Punct &&
                       (cur_.text == "/" || cur_.text == "*" || cur_.text == "^" ||
                        cur_.text == "-" || cur_.text == "+" || cur_.text == "(" || cur_.text == ")" ||
                        cur_.text == "." || cur_.text == "%")) {
                const bool sign = cur_.text == "+" || cur_.text == "-";
                if (sign && previous_was_word && cur_.spaced) text += ' ';
                text += cur_.text;
                previous_was_word = sign || cur_.text == "%"; // 지수 부호와 숫자 사이의 틈을 보존한다.
            } else if (cur_.kind == Tok::End) {
                syntax_error(open, "unterminated unit; close it with ']'");
            } else {
                unexpected("a unit symbol, operator or ']'");
            }
            any = true;
            advance(true);
        }
    }

    // ----- 식 -----------------------------------------------------

    bool is_assignment_op() const {
        return cur_.kind == Tok::Punct &&
               (cur_.text == "=" || cur_.text == "+=" || cur_.text == "-=" || cur_.text == "*=" ||
                cur_.text == "/=" || cur_.text == "%=" || cur_.text == "&=" || cur_.text == "|=" ||
                cur_.text == "^=");
    }

    bool is_shift_assign_op() const {
        if (!is_punct("<") && !is_punct(">")) return false;
        const std::string_view expected_next = is_punct("<") ? "<=" : ">=";
        Lexer probe = lexer_;
        const Token next = probe.next();
        return next.kind == Tok::Punct && next.text == expected_next && !next.spaced;
    }

    // 보호된 진입점을 거쳐 재귀하므로 대입 연쇄도 제한된다.
    Expr parse_expression() {
        DepthGuard guard(*this, cur_.pos);
        Expr target = parse_pipe();
        if (is_shift_assign_op()) {
            const Position pos = cur_.pos;
            std::string op = is_punct("<") ? "<<=" : ">>=";
            mark(formatting::Role::ShiftFirst);
            advance();
            advance();
            Expr assign = make_node(Expr::Kind::Assign, pos, std::move(op));
            assign.args.push_back(std::move(target));
            assign.args.push_back(parse_expression());
            seal(assign);
            return assign;
        }
        if (!is_assignment_op()) return target;
        Expr assign = make_node(Expr::Kind::Assign, cur_.pos, cur_.text);
        advance();
        assign.args.push_back(std::move(target));
        assign.args.push_back(parse_expression());
        seal(assign);
        return assign;
    }

    Expr parse_pipe() {
        Expr input = parse_range();
        while (is_punct("|>")) {
            const Position pipe = cur_.pos;
            advance();
            bool ends_in_call = false;
            Expr target = parse_postfix(&ends_in_call);
            if (!ends_in_call)
                syntax_error(pipe, "the right side of '|>' must end with a call, e.g. x |> f(a)");
            insert_pipe_argument(target, std::move(input));
            input = std::move(target);
        }
        return input;
    }

    // The receiver remains first. Reuse the normal call AST so argument evaluation,
    // effects, name resolution and ownership checks follow ordinary calls.
    void insert_pipe_argument(Expr& target, Expr input) {
        if (target.kind == Expr::Kind::OptionalChain) {
            insert_pipe_argument(target.args.back(), std::move(input));
        } else if (target.kind == Expr::Kind::Scope) {
            if (!target.args.empty())
                syntax_error(target.pos, "task::scope already has a body and takes only one argument");
            if (!inline_task_binder(input))
                syntax_error(input.pos, "task::scope requires 'async |name| { ... }' as its body");
            append_task_body(target, std::move(input));
        } else {
            if (target.kind == Expr::Kind::Timeout && target.args.size() != 1)
                syntax_error(target.pos, "task::timeout_at already has a deadline; omit it to pipe one in");
            const int first = (target.kind == Expr::Kind::Method || target.indirect_call) ? 1 : 0;
            target.args.insert(target.args.begin() + first, std::move(input));
            if (!target.argument_labels.empty())
                target.argument_labels.insert(target.argument_labels.begin() + first, FieldName{});
        }
        seal(target);
    }

    bool is_range_op() const { return cur_.kind == Tok::Punct && is_range_operator(cur_.text); }

    // 범위는 '||'보다 느슨하고 파이프보다 강하게 결합한다.  비결합적이며
    // 두 경계가 모두 필요하다. 경계를 생략한 형태는 잘못 구문 분석하지 않고
    // 여기서(상한) 그리고 parse_primary에서(하한) 거부한다.
    Expr parse_range() {
        Expr lower = parse_disjunction();
        if (!is_range_op()) return lower;
        Expr range = make_node(Expr::Kind::Range, cur_.pos, cur_.text);
        mark(formatting::Role::Range);
        advance();  // '..' 또는 '..='
        if (in_slice_index_ && is_punct("]")) {
            if (range.text == "..=") {
                syntax_error(range.pos, "an inclusive slice range '..=' requires an upper bound");
            }
            range.range_open_end = true;
            range.args.push_back(std::move(lower));
            seal(range);
            return range;
        }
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

    // '&&'는 비교식보다 낮은 우선순위로 왼쪽 결합 트리를 만든다.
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

    // 자식이 없는 노드(높이 1)를 만든다.
    static Expr make_node(Expr::Kind kind, Position pos, std::string text) {
        return Expr{kind, pos, std::move(text), {}, {}, 1, {}, {}, {}};
    }

    bool is_comparison_op() const {
        return cur_.kind == Tok::Punct && is_comparison(cur_.text) && !is_shift_assign_op();
    }

    // 비교는 병합보다 느슨하게 결합하며 비결합적이다.
    Expr parse_comparison() {
        Expr left = parse_coalesce();
        if (!is_comparison_op()) return left;
        std::string op = cur_.text;
        const Position pos = cur_.pos;
        advance();
        Expr right = parse_coalesce();
        left = make_binary(std::move(op), pos, std::move(left), std::move(right));
        if (is_comparison_op()) {
            syntax_error(cur_.pos, "comparison operators cannot be chained; add parentheses, "
                                   "e.g. (a < b) == c");
        }
        return left;
    }

    Expr parse_coalesce() {
        Expr left = parse_bitor();
        if (!is_punct("??")) return left;
        DepthGuard guard(*this, cur_.pos);
        Expr coalesce = make_node(Expr::Kind::Coalesce, cur_.pos, {});
        advance();
        coalesce.args.push_back(std::move(left));
        coalesce.args.push_back(parse_coalesce());
        seal(coalesce);
        return coalesce;
    }

    bool is_shift_op(std::string_view ch) const {
        if (!is_punct(ch)) return false;
        Lexer probe = lexer_;
        const Token next = probe.next();
        return next.kind == Tok::Punct && next.text == ch && !next.spaced;
    }

    Expr parse_bitor() {
        Expr left = parse_bitxor();
        while (is_punct("|")) {
            const Position pos = cur_.pos;
            mark(formatting::Role::BinaryBit);
            advance();
            Expr right = parse_bitxor();
            left = make_binary("|", pos, std::move(left), std::move(right));
        }
        return left;
    }

    Expr parse_bitxor() {
        Expr left = parse_bitand();
        while (is_punct("^")) {
            const Position pos = cur_.pos;
            advance();
            Expr right = parse_bitand();
            left = make_binary("^", pos, std::move(left), std::move(right));
        }
        return left;
    }

    Expr parse_bitand() {
        Expr left = parse_shift();
        while (is_punct("&")) {
            const Position pos = cur_.pos;
            mark(formatting::Role::BinaryBit);
            advance();
            Expr right = parse_shift();
            left = make_binary("&", pos, std::move(left), std::move(right));
        }
        return left;
    }

    Expr parse_shift() {
        Expr left = parse_additive();
        while (is_shift_op("<") || is_shift_op(">")) {
            std::string op = is_punct("<") ? "<<" : ">>";
            const Position pos = cur_.pos;
            mark(formatting::Role::ShiftFirst);
            advance();
            advance();
            Expr right = parse_additive();
            left = make_binary(std::move(op), pos, std::move(left), std::move(right));
        }
        return left;
    }

    // `{ statements }`를 중괄호 위치에 놓인 Block 식으로 구문 분석한다.
    Expr parse_block_expr(std::string_view what) {
        DepthGuard guard(*this, cur_.pos);
        SliceIndexScope slice_scope(*this, false);
        Expr block = make_node(Expr::Kind::Block, cur_.pos, {});
        if (const auto omitted = omitted_block()) {
            block.omitted_block = omitted;
            consume_omitted_block();
        } else {
            parse_block(block.body, what);
        }
        seal(block);
        return block;
    }

    // 조건 패턴은 성공 블록에 바인딩을 준다. if-let만
    // 대체 갈래가 필요하다. 실패한 while-let은 루프를 벗어난다.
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
            auto patterns = parse_alternatives();
            reject_pattern_guard(loop ? "a while-let" : "an if-let");
            expect_punct("=", loop ? "after the while-let pattern" : "after the if-let pattern");
            node.arms.push_back(MatchArm{std::move(patterns), std::nullopt, 1});
        }
        {
            LiteralScope scope(*this, false); // 머리 뒤의 중괄호가 본문을 연다.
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
                node.arms.push_back(MatchArm{{{.kind = Pattern::Kind::Wildcard, .pos = fallback, .fields = {}}},
                                             std::nullopt, 2});
            }
        }
        seal(node);
        return node;
    }

    // `for pattern in iterable { ... }`를 구문 분석한다.  패턴은
    // let / while-let 규칙(단순 바인더, '_', 대안, 가드 없음)을 따른다.
    // iterable은 조건 머리이므로 그 '{'가 본문을 연다. 반복 계약은 검사기의 소관이다.
    Expr parse_for() {
        const Position pos = cur_.pos;
        DepthGuard guard(*this, pos);
        advance();  // 'for'
        Expr node = make_node(Expr::Kind::For, pos, {});
        if (is_word("await")) {
            node.for_await = cur_.pos;
            advance();
        }
        auto patterns = parse_alternatives();
        reject_pattern_guard("a for loop");
        if (!is_word("in")) unexpected("'in' after the for pattern");
        advance();  // 'in'
        node.arms.push_back(MatchArm{std::move(patterns), std::nullopt, 1});
        {
            LiteralScope scope(*this, false); // 머리 뒤의 중괄호가 본문을 연다.
            node.args.push_back(parse_expression());
        }
        if (!is_punct("{")) unexpected("'{' to open the for block");
        node.args.push_back(parse_block_expr("for block"));
        seal(node);
        return node;
    }

    // `loop block`을 구문 분석한다. 조건이 없으므로 본문의 '{'를 바로 연다.
    Expr parse_loop() {
        const Position pos = cur_.pos;
        DepthGuard guard(*this, pos);
        advance();  // 'loop'
        Expr node = make_node(Expr::Kind::Loop, pos, {});
        if (!is_punct("{")) unexpected("'{' to open the loop block");
        node.args.push_back(parse_block_expr("loop block"));
        seal(node);
        return node;
    }

    // 'break'(선택적인 값 하나) 또는 'continue'를 구문 분석한다. 값을 받는 반복문이 `loop`인지와
    // 루프 안에 있는지는 검사기의 소관이다.
    Expr parse_jump() {
        const bool is_break = is_word("break");
        Expr node = make_node(is_break ? Expr::Kind::Break : Expr::Kind::Continue, cur_.pos, {});
        DepthGuard guard(*this, cur_.pos);
        advance();
        if (is_break && begins_break_value()) node.args.push_back(parse_expression());
        seal(node);
        return node;
    }

    Expr parse_return() {
        Expr node = make_node(Expr::Kind::Return, cur_.pos, {});
        DepthGuard guard(*this, cur_.pos);
        advance();
        if (begins_operand() || is_range_op() || is_punct("|") || is_punct("||"))
            node.args.push_back(parse_expression());
        seal(node);
        return node;
    }

    // 'break' 뒤에 값이 오는지 알려 준다.  범위 연산자도 포함되므로,
    // `break ..5`는 break를 하한으로 하는 범위로 읽히지 않고 값으로 읽힌다.
    bool begins_break_value() const { return begins_operand() || is_range_op(); }

    // cur_가 피연산자를 시작할 수 있는지 알려 준다(parse_unary와
    // parse_primary 참고).  '-'나 '['도 포함되므로 `break -1`과 `break [x]`는
    // break에 대한 산술이나 인덱싱으로 읽히지 않는다.  구분자, 다른
    // 연산자, '.'와 'as'는 포함되지 않으며, 조건 안의 '{'도 조건 뒤에 오는
    // 블록을 열므로 포함되지 않는다.
    bool begins_operand() const {
        switch (cur_.kind) {
            case Tok::Number:
            case Tok::String:
            case Tok::Char:
            case Tok::FormatStart:
                return true;
            case Tok::Ident:
                return !is_reserved(cur_.text) || cur_.text == "true" || cur_.text == "false" ||
                       cur_.text == "self" || cur_.text == "if" || cur_.text == "match" ||
                       cur_.text == "while" || cur_.text == "for" || cur_.text == "loop" ||
                       cur_.text == "break" || cur_.text == "continue" || cur_.text == "return" ||
                       cur_.text == "move" ||
                       async_closure_start() || async_move_start();
            case Tok::Punct:
                return is_punct("(") || is_punct("[") || is_punct("-") || is_punct("!") || is_punct("~") || is_punct("&") ||
                       (is_punct("{") && allow_struct_literal_);
            case Tok::End:
                return false;
        }
        return false;
    }

    // `pattern { '|' pattern }`를 구문 분석한다.
    std::vector<Pattern> parse_alternatives() {
        std::vector<Pattern> patterns;
        patterns.push_back(parse_pattern());
        while (is_punct("|")) {
            mark(formatting::Role::PatternOr);
            advance();
            patterns.push_back(parse_pattern());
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

    // 부호를 리터럴과 함께 넘겨 i32 범위를 검사하므로 최솟값 음수도 표현된다.
    std::int32_t pattern_integer() {
        const Position pos = cur_.pos;
        const bool negative = is_punct("-");
        if (negative) { mark(formatting::Role::Prefix); advance(); }
        if (cur_.kind != Tok::Number || !is_integer_literal(cur_.text))
            unexpected("an i32 integer literal in the match pattern");
        const auto value = parse_i32_literal(cur_.text, negative, pos);
        advance();
        return value;
    }

    Pattern parse_pattern(int depth = 0) {
        const Position pos = cur_.pos;
        if (is_punct("(")) {
            DepthGuard guard(*this, pos);
            Pattern tuple{.kind = Pattern::Kind::Tuple, .pos = pos, .fields = {}};
            mark(formatting::Role::GroupOpen);
            advance();
            if (is_punct(")")) unexpected("a name, '_' or nested tuple in the tuple pattern");
            for (;;) {
                auto child = payload_pattern(depth + 1);
                tuple.fields.push_back({{}, std::move(child)});
                if (!is_punct(",")) break;
                advance();
                if (is_punct(")")) unexpected("a pattern after ','");
            }
            expect_punct(")", "to close the tuple pattern");
            return tuple;
        }
        if (is_word("_")) {
            advance();
            return {.kind = Pattern::Kind::Wildcard, .pos = pos, .fields = {}};
        }
        if (is_word("true") || is_word("false")) {
            const auto value = is_word("true") ? 1 : 0;
            advance();
            return {.kind = Pattern::Kind::Boolean, .pos = pos, .lo = value, .hi = value, .fields = {}};
        }
        constexpr const char* string_range = "range patterns require i32 literals";
        if (cur_.kind == Tok::String) {
            Pattern pattern{.kind = Pattern::Kind::String, .pos = pos, .fields = {}};
            pattern.literal = cur_.text;
            advance();
            if (is_range_op()) syntax_error(cur_.pos, string_range);
            return pattern;
        }
        if (cur_.kind == Tok::Char) {
            const auto lo_cp = static_cast<std::int32_t>(decode_single_utf8_scalar(cur_.text));
            advance();
            if (!is_range_op()) return {.kind = Pattern::Kind::Char, .pos = pos, .lo = lo_cp, .hi = lo_cp, .fields = {}};
            const bool inclusive = is_punct("..=");
            mark(formatting::Role::Range);
            advance();
            if (cur_.kind != Tok::Char) syntax_error(cur_.pos, "expected a character literal on the right of a char range pattern");
            const auto hi_cp = static_cast<std::int32_t>(decode_single_utf8_scalar(cur_.text));
            advance();
            if (hi_cp < lo_cp || (!inclusive && hi_cp == lo_cp))
                throw Diagnostic{pos, "E_MATCH", "match range contains no char value"};
            return {.kind = Pattern::Kind::Char, .pos = pos, .lo = lo_cp, .hi = inclusive ? hi_cp : hi_cp - 1, .fields = {}};
        }
        if (cur_.kind == Tok::FormatStart)
            syntax_error(pos, "use a plain string literal in a pattern");
        if (cur_.kind == Tok::Ident && !is_reserved(cur_.text)) return parse_variant_pattern(depth);
        if (cur_.kind == Tok::Ident) expect_name("a variable name");  // 예약어
        if (cur_.kind != Tok::Number && !is_punct("-"))
            unexpected("a variable name, boolean, string literal, signed i32 literal, "
                       "i32 range, qualified variant or '_' pattern");
        const auto lo = pattern_integer();
        if (!is_range_op()) return {.kind = Pattern::Kind::Integer, .pos = pos, .lo = lo, .hi = lo, .fields = {}};
        const bool inclusive = is_punct("..=");
        mark(formatting::Role::Range);
        advance();
        if (cur_.kind == Tok::String || cur_.kind == Tok::FormatStart) syntax_error(cur_.pos, string_range);
        const auto end = pattern_integer();
        if (end < lo || (!inclusive && end == lo))
            throw Diagnostic{pos, "E_MATCH", "match range contains no i32 value"};
        return {.kind = Pattern::Kind::Integer, .pos = pos, .lo = lo, .hi = inclusive ? end : end - 1, .fields = {}};
    }

    static std::uint32_t decode_single_utf8_scalar(std::string_view utf8) {
        if (utf8.empty()) return 0;
        const auto b0 = static_cast<unsigned char>(utf8[0]);
        if (b0 < 0x80) return utf8.size() == 1 ? b0 : 0;
        std::size_t expected = 0;
        std::uint32_t cp = 0;
        std::uint32_t min_cp = 0;
        if ((b0 & 0xE0) == 0xC0) { expected = 2; cp = b0 & 0x1Fu; min_cp = 0x80u; }
        else if ((b0 & 0xF0) == 0xE0) { expected = 3; cp = b0 & 0x0Fu; min_cp = 0x800u; }
        else if ((b0 & 0xF8) == 0xF0) { expected = 4; cp = b0 & 0x07u; min_cp = 0x10000u; }
        else return 0;
        if (utf8.size() != expected) return 0;
        for (std::size_t i = 1; i < expected; ++i) {
            const auto bi = static_cast<unsigned char>(utf8[i]);
            if ((bi & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (bi & 0x3Fu);
        }
        if (cp < min_cp || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) return 0;
        return cp;
    }

    // `Type::Variant`, `Type::Variant(a, _)` 또는
    // `Type::Variant { field, field: name, field: _, .. }`를 구문 분석한다.  패턴은
    // 타입 이름 위치에 놓이고 변형 이름을 따로 기록하며,
    // 둘의 해석은 검사기에 맡긴다.
    Pattern parse_variant_pattern(int depth) {
        Pattern pattern{.kind = Pattern::Kind::Variant, .pos = cur_.pos, .fields = {}};
        const std::string type = expect_name("an enum type name in the pattern");
        if (is_punct("<")) {
            syntax_error(cur_.pos, "generic arguments are not supported in variant patterns");
        }
        const bool qualified = is_punct("::");
        const bool bare_tuple = (type == "Ok" || type == "Err" || type == "Some") && is_punct("(");
        const bool bare_none = type == "None" && !is_punct("(") && !is_punct("{");
        if (!qualified && !bare_tuple) {
            if (is_punct("(") || is_punct("{")) {
                syntax_error(pattern.pos, "a variant pattern must be qualified with its enum "
                                          "type, as in Type::Variant; a bare name binds the "
                                          "whole value");
            }
            pattern.kind = Pattern::Kind::Binding;  // 값 전체 바인딩, 식별자 위치
            pattern.path = type;
            pattern.contextual_none = bare_none;
            pattern.variant_pos = pattern.pos;
            return pattern;
        }
        if (depth >= kMaxNesting)
            syntax_error(pattern.pos, "pattern nesting is too deep; bind the payload and match it separately");
        pattern.path = type;
        pattern.variant_pos = pattern.pos;
        if (qualified) {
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
            if (type == "RoundingMode") {
                if (is_punct("::")) {
                    syntax_error(cur_.pos, "expected Trunc, Floor, Ceil, HalfUp or HalfEven after RoundingMode::");
                }
                const auto mode = rounding_mode_named(variant);
                if (!mode) {
                    syntax_error(pattern.variant_pos,
                                 "expected Trunc, Floor, Ceil, HalfUp or HalfEven in a rounding mode pattern");
                }
                pattern.kind = Pattern::Kind::RoundingMode;
                pattern.lo = pattern.hi = static_cast<std::int32_t>(*mode);
                return pattern;
            }
            pattern.path += "::" + variant;
            // `한정자::열거형::변형`은 직접 가져온 모듈의 공개 열거형이다. 해석은 검사기가 한다.
            if (is_punct("::")) {
                advance();  // '::'
                if (is_punct("<")) {
                    syntax_error(cur_.pos, "generic arguments are not supported in variant patterns");
                }
                pattern.variant_pos = cur_.pos;
                pattern.path += "::" + expect_name("a variant name after '::' in the pattern");
            }
            if (is_punct("::")) {
                syntax_error(cur_.pos, "a variant pattern is written Type::Variant or "
                                       "module::Type::Variant; longer paths are not supported in patterns");
            }
        }

        if (is_punct("(")) {
            pattern.form = VariantForm::Tuple;
            advance();  // '('
            Lexer probe = lexer_;
            if (is_punct("(") && probe.next().text == ")") {
                pattern.unit_payload = cur_.pos;
                mark(formatting::Role::GroupOpen);
                advance();
                expect_punct(")", "to close the unit payload pattern");
                if (is_punct(",")) advance();
                expect_punct(")", "after the unit payload pattern");
                return pattern;
            }
            while (!is_punct(")")) {
                auto child = payload_pattern(depth + 1);
                pattern.fields.push_back({{}, std::move(child)});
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
                FieldName field{cur_.pos, expect_name("a field name or '..' in the record pattern")};
                Pattern child{.kind = field.name == "_" ? Pattern::Kind::Wildcard : Pattern::Kind::Binding,
                              .pos = field.pos, .fields = {}};
                if (child.kind == Pattern::Kind::Binding) child.path = field.name;
                if (is_punct(":")) {
                    advance();
                    child = payload_pattern(depth + 1);
                }
                pattern.fields.push_back({std::move(field), std::move(child)});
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

    Pattern payload_pattern(int depth) {
        if (is_range_op()) {
            syntax_error(cur_.pos, "'..' is only supported as the last entry of a record "
                                   "pattern, e.g. Type::Variant { field, .. }");
        }
        return parse_pattern(depth);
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
            arm.patterns = parse_alternatives();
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

    // 자식이 완성된 노드의 높이를 기록하고, kMaxTreeHeight를 넘으면
    // 거부한다.  자식은 만들어질 때 봉인되었으므로 이는
    // O(자식 수)이고 트리 전체 비용은 O(노드 수)다.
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
        while (is_punct("*") || is_punct("/") || is_punct("%")) {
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
            TypeExpr type = parse_type(/*in_cast=*/true);
            Expr cast = make_node(Expr::Kind::Cast, pos, type.name);
            cast.cast_type = std::make_shared<const TypeExpr>(std::move(type));
            cast.args.push_back(std::move(value));
            seal(cast);
            value = std::move(cast);
            if (is_punct("?") || is_punct("?.")) value = parse_postfix_tail(std::move(value));
        }
        return value;
    }

    Expr parse_unary() {
        // 단항 `*`는 역참조다. 곱셈의 `*`는 parse_multiplicative가 왼쪽 피연산자 뒤에서 먼저 소비한다.
        if (is_punct("-") || is_punct("!") || is_punct("~") || is_punct("&") || is_punct("*")) {
            mark(formatting::Role::Prefix);
            DepthGuard guard(*this, cur_.pos);
            const Position pos = cur_.pos;
            std::string op = cur_.text;
            advance();
            if (op == "&" && is_word("mut")) {
                op = "&mut";
                advance();
            }
            Expr operand = parse_unary();
            Expr unary = make_node(Expr::Kind::Unary, pos, std::move(op));
            unary.args.push_back(std::move(operand));
            seal(unary);
            return unary;
        }
        return parse_postfix();
    }

    Expr parse_question(Expr result) {
        Expr propagate = make_node(Expr::Kind::Propagate, cur_.pos, {});
        advance();
        propagate.args.push_back(std::move(result));
        seal(propagate);
        return propagate;
    }

    Expr parse_postfix(bool* ends_in_call = nullptr) {
        const bool named_primary = cur_.kind == Tok::Ident;
        const bool parenthesized = is_punct("(");
        Expr primary = parse_primary(ends_in_call != nullptr);
        const auto kind = primary.kind;
        const bool needs_pipe_argument = (kind == Expr::Kind::Scope && primary.args.empty()) ||
            (kind == Expr::Kind::Timeout && primary.args.size() == 1);
        // 괄호 안의 호출만으로는 여기서 요구하는 마지막 호출 후위가 되지 않는다.
        if (ends_in_call) *ends_in_call = named_primary && (kind == Expr::Kind::Call ||
                                                           kind == Expr::Kind::Scope || kind == Expr::Kind::Timeout);
        Expr result = parse_postfix_tail(std::move(primary), ends_in_call, parenthesized);
        if (needs_pipe_argument && result.kind != kind)
            syntax_error(result.pos, "a task call missing an argument must be the final pipe target");
        return result;
    }

    Expr parse_postfix_tail(Expr receiver, bool* ends_in_call = nullptr, bool parenthesized = false) {
        for (;;) {
            if (receiver.kind == Expr::Kind::Closure && is_punct("(")) {
                receiver.kind = Expr::Kind::Call;
                receiver.closure_invocation = true;
                parse_arguments(receiver);
                if (ends_in_call) *ends_in_call = true;
                seal(receiver);
                parenthesized = false;
                continue;
            }
            if (is_punct("(") &&
                (parenthesized || receiver.kind == Expr::Kind::Call || receiver.kind == Expr::Kind::Method ||
                 receiver.kind == Expr::Kind::Index || receiver.kind == Expr::Kind::Field ||
                 receiver.kind == Expr::Kind::Unary || receiver.kind == Expr::Kind::Name)) {
                Expr call = make_node(Expr::Kind::Call, cur_.pos, {});
                call.indirect_call = true;
                call.args.push_back(std::move(receiver));
                parse_arguments(call);
                if (ends_in_call) *ends_in_call = true;
                seal(call);
                receiver = std::move(call);
                parenthesized = false;
                continue;
            }
            parenthesized = false;
            if (is_punct("[")) {
                if (ends_in_call) *ends_in_call = false;
                const Position pos = cur_.pos;
                mark(formatting::Role::IndexOpen);
                advance();  // '['
                if (is_punct("]")) unexpected("an index expression inside '[ ]'");
                Expr index = make_node(Expr::Kind::Index, pos, {});
                index.args.push_back(std::move(receiver));
                {
                    LiteralScope scope(*this, true);
                    SliceIndexScope slice_scope(*this, true);
                    if (is_range_op()) {
                        Expr range = make_node(Expr::Kind::Range, cur_.pos, cur_.text);
                        range.range_open_start = true;
                        mark(formatting::Role::Range);
                        advance();
                        if (is_punct("]")) {
                            if (range.text == "..=") {
                                syntax_error(range.pos, "an inclusive slice range '..=' requires an upper bound");
                            }
                            range.range_open_end = true;
                        } else {
                            if (!begins_operand() && !is_punct("{")) {
                                unexpected("an upper bound after '" + range.text + "'");
                            }
                            range.args.push_back(parse_disjunction());
                            if (is_range_op()) {
                                syntax_error(cur_.pos, "range operators cannot be chained; write a range with two i32 bounds");
                            }
                        }
                        seal(range);
                        index.args.push_back(std::move(range));
                    } else {
                        index.args.push_back(parse_expression());
                    }
                    expect_punct("]", "to close the index");
                }
                seal(index);
                receiver = std::move(index);
                continue;
            }
            if (is_punct("?")) {
                if (ends_in_call) *ends_in_call = false;
                receiver = parse_question(std::move(receiver));
                continue;
            }
            if (is_punct("?.")) {
                const Position pos = cur_.pos;
                DepthGuard guard(*this, pos);
                Expr chain = make_node(Expr::Kind::OptionalChain, pos, {});
                advance();
                chain.args.push_back(std::move(receiver));
                Expr member = parse_member(make_node(Expr::Kind::ChainValue, pos, {}), false);
                if (ends_in_call) *ends_in_call = member.kind == Expr::Kind::Method;
                chain.args.push_back(parse_postfix_tail(std::move(member), ends_in_call));
                seal(chain);
                return chain;
            }
            if (!is_punct(".")) break;
            advance(true);
            receiver = parse_member(std::move(receiver));
            if (ends_in_call) *ends_in_call = receiver.kind == Expr::Kind::Method;
        }
        return receiver;
    }

    Expr parse_member(Expr receiver, bool allow_tuple_index = true) {
        const Position pos = cur_.pos;
        if (allow_tuple_index && cur_.kind == Tok::Number) {
            Expr access = make_node(Expr::Kind::Field, pos, cur_.text);
            advance();
            access.args.push_back(std::move(receiver));
            seal(access);
            return access;
        }
        if (is_word("await")) {
            advance();
            if (is_punct("("))
                syntax_error(cur_.pos, "'.await' is not a method; write 'expr.await' without parentheses");
            Expr await = make_node(Expr::Kind::Await, pos, {});
            await.args.push_back(std::move(receiver));
            seal(await);
            return await;
        }
        std::string member = expect_name("a field or method name after '.'");
        std::optional<TypeExpr> type_argument;
        std::vector<TypeExpr> extra_type_arguments;
        if (is_punct("::")) {
            advance();
            const DepthGuard generic(*this, cur_.pos);
            expect_punct("<", "after '::' in an explicit method type argument");
            type_argument = parse_type();
            while (is_punct(",")) {
                advance();
                if (is_punct(">") || is_punct(">>")) break;
                extra_type_arguments.push_back(parse_type());
            }
            expect_close_angle("after the method type argument list");
        }
        const bool call = type_argument || is_punct("(");
        Expr access = make_node(call ? Expr::Kind::Method : Expr::Kind::Field, pos, std::move(member));
        access.args.push_back(std::move(receiver));
        access.method_type_argument = std::move(type_argument);
        access.extra_method_type_arguments = std::move(extra_type_arguments);
        if (call) parse_arguments(access);
        seal(access);
        return access;
    }
    bool argument_label() const {
        if (cur_.kind != Tok::Ident || is_reserved(cur_.text)) return false;
        Lexer lookahead = lexer_;
        try {
            const Token next = lookahead.next();
            return next.kind == Tok::Punct && next.text == ":";
        } catch (const Diagnostic&) { return false; }
    }

    // 소스 순서대로 식을 보관한다. 메서드 수신자는 첫 위치 인자다.
    void parse_arguments(Expr& call) {
        LiteralScope scope(*this, true);
        expect_punct("(", "to open the argument list");
        if (is_punct(")")) {
            advance();
            return;
        }
        for (;;) {
            if (argument_label()) {
                if (call.argument_labels.empty()) call.argument_labels.resize(call.args.size());
                const Position at = cur_.pos;
                auto label = expect_name("an argument name");
                expect_punct(":", "after the argument name");
                call.argument_labels.push_back({at, std::move(label)});
            } else if (!call.argument_labels.empty()) {
                syntax_error(cur_.pos, "positional arguments must precede named arguments");
            }
            call.args.push_back(parse_expression());
            if (!is_punct(",")) break;
            advance();
            if (is_punct(")")) break;  // 선택적 후행 쉼표
        }
        expect_punct(")", "to close the argument list");
    }

    bool async_closure_start() const {
        if (!is_word("async")) return false;
        Lexer probe = lexer_;
        try {
            const Token next = probe.next();
            return next.kind == Tok::Punct && (next.text == "|" || next.text == "||");
        } catch (const Diagnostic&) { return false; }
    }

    bool async_move_start() const {
        if (!is_word("async")) return false;
        Lexer probe = lexer_;
        try {
            const Token moving = probe.next();
            const Token opening = probe.next();
            return moving.kind == Tok::Ident && moving.text == "move" &&
                opening.kind == Tok::Punct && opening.text == "{";
        } catch (const Diagnostic&) { return false; }
    }

    Expr parse_async_move() {
        Expr future = make_node(Expr::Kind::AsyncMove, cur_.pos, {});
        advance(); // async
        advance(); // move
        parse_block(future.body, "async move body");
        seal(future);
        return future;
    }

    Expr parse_closure(bool moving, bool asynchronous = false) {
        const Position pos = cur_.pos;
        DepthGuard guard(*this, pos);
        if (moving || asynchronous) advance();
        Expr closure = make_node(moving ? Expr::Kind::MoveClosure : Expr::Kind::Closure, pos, {});
        closure.closure_async = asynchronous;
        bool trailing_parameter_comma = false;
        if (is_punct("||")) {
            advance();
        } else {
            mark(formatting::Role::Prefix);
            expect_punct("|", moving ? "after move to open the capture closure's parameters"
                                     : "to open the closure's parameters");
            if (!is_punct("|")) {
                for (;;) {
                    Parameter param;
                    param.pos = cur_.pos;
                    param.name = expect_name("a closure parameter name");
                    if (moving || is_punct(":")) {
                        expect_punct(":", "followed by the closure parameter type");
                        param.type = parse_type();
                    }
                    closure.params.push_back(std::move(param));
                    if (!is_punct(",")) break;
                    advance();
                    if (is_punct("|")) {
                        trailing_parameter_comma = true;
                        break;
                    }
                }
            }
            mark(formatting::Role::BinderClose);
            expect_punct("|", "to close the capture closure's parameters");
        }
        if (is_punct("->")) {
            advance();
            closure.closure_result = parse_type();
        }
        if ((!asynchronous && !closure.closure_result.empty()) || is_punct("{")) {
            if (asynchronous && closure.params.size() == 1 && closure.params.front().type.empty() &&
                closure.closure_result.empty() && !trailing_parameter_comma) {
                closure.task_binder_block = cur_.pos;
                closure.omitted_block = omitted_block();
            }
            if (closure.omitted_block) consume_omitted_block();
            else parse_block(closure.body, moving ? "move closure body" : "closure body");
        } else {
            Expr tail = parse_expression();
            closure.body.push_back({Statement::Kind::Tail, tail.pos, {}, {}, {std::move(tail)}});
        }
        seal(closure);
        return closure;
    }

    Expr parse_primary(bool pipe_target = false) {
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
            case Tok::Char: {
                Expr ch = make_node(Expr::Kind::Char, pos, cur_.text);
                ch.char_value = decode_single_utf8_scalar(ch.text);
                advance();
                return ch;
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
                if (cur_.text == "move") return parse_closure(true);
                if (async_move_start()) return parse_async_move();
                if (async_closure_start()) return parse_closure(false, true);
                if (cur_.text == "match") return parse_match();
                if (cur_.text == "for") return parse_for();
                if (cur_.text == "loop") return parse_loop();
                if (cur_.text == "unsafe") return parse_unsafe_block(std::nullopt, pos);
                if (cur_.text == "return") return parse_return();
                if (cur_.text == "break" || cur_.text == "continue") return parse_jump();
                if (cur_.text == "self") {
                    // 'self'가 어디서 유효 범위에 있는지는 검사기가 정한다.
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
                return parse_path(pipe_target);
            case Tok::Punct:
                if (is_punct("||")) return parse_closure(false);
                if (is_punct("|")) return parse_closure(false);
                if (is_punct("(")) {
                    LiteralScope scope(*this, true);
                    SliceIndexScope slice_scope(*this, false);
                    mark(formatting::Role::GroupOpen);
                    advance();
                    if (is_punct(")")) {
                        advance();
                        return make_node(Expr::Kind::Unit, pos, {});
                    }
                    Expr inner = parse_expression();
                    if (is_punct(",")) {
                        Expr tuple = make_node(Expr::Kind::Tuple, pos, {});
                        tuple.args.push_back(std::move(inner));
                        while (is_punct(",")) {
                            advance();
                            if (is_punct(")")) break;
                            tuple.args.push_back(parse_expression());
                        }
                        expect_punct(")", "to close the tuple expression");
                        seal(tuple);
                        return tuple;
                    }
                    expect_punct(")", "to close the parenthesised expression");
                    inner.task_binder_block.reset();
                    return inner;
                }
                if (is_punct("[")) return parse_array();
                if (is_punct("{")) return parse_block_expr("block expression");
                if (is_punct("#[") && peek_attribute_name() == "safety") return parse_safety_unsafe();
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

    // 배열 리터럴 `[]`, `[a, b,]` 또는 반복 `[value; N]`을 구문 분석한다.  현재
    // 토큰은 여는 '['이며 노드는 그 위치에 놓인다.
    Expr parse_array() {
        const Position pos = cur_.pos;
        DepthGuard guard(*this, pos);
        LiteralScope scope(*this, true);
        SliceIndexScope slice_scope(*this, false);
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
            if (is_punct("]")) break;  // 선택적 후행 쉼표
            array.args.push_back(parse_expression());
        }
        expect_punct("]", "to close the array literal");
        seal(array);
        return array;
    }

    // 이름 또는 `io::println`이나
    // `Point3::<Lps>::new` 같은 호출 경로를 공백 없이 정규화해 구문 분석한다.  한정 경로는
    // 전체 텍스트를 유지하며 Call(`Shape::Circle(r)`), 단위 변형이면 Name
    // (`Shape::Empty`), 레코드 변형이면 Construct
    // (`Shape::Box { w, h }`)가 된다. 탐색은 노드를 마지막 세그먼트에 대응시킨다.
    Expr parse_path(bool pipe_target) {
        const Position pos = cur_.pos;
        std::string path = expect_name("a name");
        if ((path == "loinc" || path == "snomed" || path == "kcd") && is_punct("!")) {
            mark(formatting::Role::MacroBang);
            advance();
            expect_punct("(", "after " + path + "!");
            if (cur_.kind != Tok::String) unexpected("one string literal for " + path + "!");
            Expr code = make_node(Expr::Kind::CodeLiteral, pos, path);
            code.args.push_back(make_node(Expr::Kind::String, cur_.pos, cur_.text));
            advance();
            if (path == "kcd") {
                expect_punct(",", "before the KCD edition");
                if (!is_word("edition")) unexpected("the named argument 'edition'");
                advance();
                expect_punct(":", "after 'edition'");
                const Position edition_pos = cur_.pos;
                code.args.push_back(make_node(Expr::Kind::Number, edition_pos, expect_kcd_edition()));
            }
            skip_trailing_comma();
            expect_punct(")", "after the " + path + "! literal");
            seal(code);
            return code;
        }
        std::string last_segment = path;
        Position last_pos = pos;
        bool qualified = false;
        bool generic = false;          // 경로에 '::<...>'가 들어 있다
        bool generic_pending = false;  // 아직 '::name'이 뒤따르지 않은 제네릭 인수
        std::shared_ptr<PathGeneric> path_generic;

        while (is_punct("::")) {
            qualified = true;
            advance();
            if (is_punct("<")) {
                const bool element_type = path == "Vec" || path == "Arc" || path == "Phi" ||
                    path == "Cell" || path == "Channel" || path == "Mutex" || path == "RwLock" ||
                    path == "channel::bounded";
                const bool spatial = last_segment == "Point3" || last_segment == "Affine";
                const bool structure_literal = !element_type && !spatial;
                const Position argument_pos = cur_.pos;
                const auto invalid = [&] {
                    syntax_error(argument_pos, "generic arguments are only supported as "
                                                "Vec::<T>, Arc::<T>, Point3::<Frame> and Affine::<Ras,Lps>");
                };
                if (generic_pending) invalid();
                const DepthGuard guard(*this, argument_pos);
                mark(formatting::Role::GenericOpen);
                advance();
                std::string base_before = path;
                std::vector<TypeExpr> parsed_args;
                std::string generics;
                if (spatial) {
                    const Position fpos = cur_.pos;
                    std::string frame = expect_frame();
                    generics = frame;
                    parsed_args.push_back(TypeExpr::named(fpos, std::move(frame)));
                    if (last_segment == "Affine") {
                        expect_punct(",", "between the Affine frame arguments");
                        const Position fpos2 = cur_.pos;
                        std::string frame2 = expect_frame();
                        generics += "," + frame2;
                        parsed_args.push_back(TypeExpr::named(fpos2, std::move(frame2)));
                    }
                } else {
                    TypeExpr first_arg = parse_type();
                    generics = first_arg.name;
                    parsed_args.push_back(std::move(first_arg));
                    while (is_punct(",")) {
                        advance();
                        if (is_punct(">") || is_punct(">>")) break;
                        TypeExpr next_arg = parse_type();
                        generics += "," + next_arg.name;
                        parsed_args.push_back(std::move(next_arg));
                    }
                }
                skip_trailing_comma();
                expect_close_angle("to close the generic arguments");
                path_generic = std::make_shared<PathGeneric>(
                    PathGeneric{std::move(base_before), std::move(parsed_args), ""});
                path += "::<" + generics + ">";
                if (structure_literal) {
                    if (is_punct("{") || is_punct("(")) break;
                    if (!is_punct("::")) invalid();
                    generic_pending = true;
                    continue;
                }
                generic = true;
                if (path == "channel::bounded" && is_punct("(")) break;
                generic_pending = true;
            } else {
                last_pos = cur_.pos;
                last_segment = expect_name("a path segment after '::'");
                path += "::" + last_segment;
                if (path_generic) path_generic->rest += "::" + last_segment;
                generic_pending = false;
            }
        }

        if (generic_pending) {
            unexpected("'::' and a function name after the generic arguments");
        }
        if (is_punct("(")) {
            if (path == "task::scope" || path == "task::timeout_at") return parse_task_scope(pos, path, pipe_target);
            if (locations_ && qualified) locations_->names.emplace(pos, last_pos);
            Expr call = make_node(Expr::Kind::Call, pos, std::move(path));
            call.path_generic = std::move(path_generic);
            parse_arguments(call);
            seal(call);
            return call;
        }
        if (generic) {
            syntax_error(pos, "qualified path '" + path + "' must be called; add an "
                              "argument list such as '()'");
        }
        // 호출되지 않은 한정 경로는 열거형 변형을 가리킨다. 초기화 식이 뒤따르면
        // 레코드 변형이고, 그렇지 않으면 단위 변형 값이다.  한정되지 않은 이름과
        // 같은 구조체 리터럴 규칙을 따른다.
        if (locations_ && qualified) locations_->names.emplace(pos, last_pos);
        if (is_punct("{")) {
            if (allow_struct_literal_) {
                if (head_literal_ && !*head_literal_) *head_literal_ = pos;
                Expr node = parse_construct(pos, std::move(path));
                node.path_generic = std::move(path_generic);
                return node;
            }
            if (brace_opens_named_initializer()) {
                syntax_error(pos, "a struct literal cannot appear directly in an 'if' "
                                  "condition; wrap it in parentheses, e.g. (" + path +
                                  " { ... })");
            }
        }
        Expr node = make_node(Expr::Kind::Name, pos, std::move(path));
        node.path_generic = std::move(path_generic);
        return node;
    }

    static bool inline_task_binder(const Expr& expr) {
        return expr.kind == Expr::Kind::Closure && expr.task_binder_block.has_value();
    }

    void append_task_body(Expr& node, Expr binder) {
        node.text = binder.params.front().name;
        if (locations_) locations_->names.emplace(node.pos, binder.params.front().pos);
        Expr body = make_node(Expr::Kind::Block, *binder.task_binder_block, {});
        body.body = std::move(binder.body);
        body.omitted_block = binder.omitted_block;
        seal(body);
        node.args.push_back(std::move(body));
    }

    // 시간 제한 범위에는 클로저 앞에 일반 마감 시한 식이 있다.
    Expr parse_task_scope(Position pos, const std::string& path, bool pipe_target) {
        DepthGuard guard(*this, pos);
        LiteralScope literals(*this, true);
        advance(); // '('
        const bool timed = path == "task::timeout_at";
        Expr node = make_node(timed ? Expr::Kind::Timeout : Expr::Kind::Scope, pos, {});
        if (pipe_target && !timed && is_punct(")")) {
            advance();
            return node;
        }
        if (timed) {
            Expr deadline = parse_expression();
            if (pipe_target && inline_task_binder(deadline)) {
                append_task_body(node, std::move(deadline));
                skip_trailing_comma();
                expect_punct(")", "to close " + path + "(...)");
                seal(node);
                return node;
            }
            node.args.push_back(std::move(deadline));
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

    // 이름 있는 필드나 기반 식을 가진 리터럴과 조건의 블록을 구별한다.
    // 문서의 `{ ... }` 표지에서 세 번째 점은 갱신의 기반 식이 될 수 없다.
    bool brace_opens_named_initializer() const {
        Lexer probe = lexer_;
        const Token first = probe.next();
        if (first.kind == Tok::Punct && first.text == "..") {
            const Token base = probe.next();
            return base.kind != Tok::End && !(base.kind == Tok::Punct && (base.text == "." || base.text == "}"));
        }
        if (first.kind != Tok::Ident || is_reserved(first.text)) return false;
        const Token second = probe.next();
        return second.kind == Tok::Punct && second.text == ":";
    }

    // `Name { field: expr, shorthand, ..base }`를 구문 분석한다. 현재 토큰은
    // 여는 중괄호이고, `pos`는 구조체 이름의 위치다.
    Expr parse_construct(Position pos, std::string name) {
        DepthGuard guard(*this, cur_.pos);
        LiteralScope scope(*this, true);
        Expr node = make_node(Expr::Kind::Construct, pos, std::move(name));
        advance();  // '{'
        while (!is_punct("}")) {
            if (cur_.kind == Tok::End) unexpected("'}' to close the struct literal");
            if (is_punct("..")) {
                node.update_base = cur_.pos;
                mark(formatting::Role::Prefix);
                advance();
                node.args.push_back(parse_expression());
                if (!is_punct("}")) unexpected("'}' after the struct update base");
                break;
            }
            FieldName field;
            field.pos = cur_.pos;
            field.name = expect_name("a field name in the struct literal");
            if (is_punct(":")) {
                advance();
                node.args.push_back(parse_expression());
            } else {
                // 축약형: 같은 이름의 변수로 초기화된다.
                node.args.push_back(make_node(Expr::Kind::Name, field.pos, field.name));
            }
            node.fields.push_back(std::move(field));
            if (is_punct(",")) {
                advance();
                continue;
            }
            if (!is_punct("}") && !is_punct("..")) unexpected("',' or '}' in the struct literal");
        }
        advance();  // '}'
        seal(node);
        return node;
    }

    // f"..." 리터럴을 구문 분석한다.  현재 토큰은 FormatStart이고
    // 렉서는 여는 따옴표 바로 뒤에 있으며, 그 너머는 아직 어휘 분석하지 않았다.
    Expr parse_format() {
        Expr format = diagnostics_ ? checked_format_literal() : format_literal();
        cur_.kind = Tok::FormatStart;  // 리터럴을 소비한다: 구멍의 '}'는 그 안에 있다
        advance();  // 닫는 따옴표 뒤의 토큰
        return format;
    }

    // 검사 모드는 복구나 그룹 추적 없이 서식 리터럴을 엄격하게 읽는다.
    // 실패하면 렉서가 리터럴 안에 남으므로 그 뒤의 어떤 것도 검사할 수 없다.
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

    // 닫는 따옴표에서 cur_를 갱신하지 않은 채(FormatStart 또는 마지막 구멍의 '}') 둔다.
    Expr format_literal() {
        const auto count = pieces_ ? pieces_->size() : 0;
        const Position pos = cur_.pos;
        DepthGuard guard(*this, pos);
        Expr format = make_node(Expr::Kind::Format, pos, {});
        bool first_piece = true;

        for (;;) {
            const std::size_t seg_begin = first_piece && pieces_ && !pieces_->empty()
                ? pieces_->back().begin
                : lexer_.offset();
            FormatPiece piece;
            try {
                piece = lexer_.scan_format_piece(pos);
            } catch (const Diagnostic&) {
                if (split_format_pieces_ && pieces_) {
                    const std::size_t fail_end = lexer_.offset();
                    if (first_piece && !pieces_->empty()) {
                        pieces_->back().end = fail_end;
                        pieces_->back().role = formatting::Role::String;
                    } else if (fail_end > seg_begin) {
                        pieces_->push_back({seg_begin, fail_end, formatting::Role::String});
                    }
                }
                throw;
            }
            const std::size_t seg_end = lexer_.offset();
            if (split_format_pieces_ && pieces_) {
                const std::size_t mask_end = piece.hole && seg_end > seg_begin ? seg_end - 1 : seg_end;
                if (first_piece && !pieces_->empty()) {
                    pieces_->back().end = mask_end;
                    pieces_->back().role = formatting::Role::String;
                } else if (mask_end > seg_begin) {
                    pieces_->push_back({seg_begin, mask_end, formatting::Role::String});
                }
            }
            first_piece = false;
            if (!piece.text.empty()) {
                format.args.push_back(
                    make_node(Expr::Kind::String, piece.text_pos, std::move(piece.text)));
            }
            if (!piece.hole) {
                seal(format);
                if (!split_format_pieces_) finish_raw(count, formatting::Role::String);
                return format;
            }

            advance();  // 구멍 안의 첫 토큰
            if (is_punct("}")) {
                syntax_error(cur_.pos, "empty interpolation '{}' in format string; put an "
                                       "expression inside or write '{{' for a literal brace");
            }
            if (cur_.kind == Tok::End) {
                syntax_error(pos, "unterminated format string; add a closing '\"'");
            }
            {
                LiteralScope scope(*this, true);
                SliceIndexScope slice_scope(*this, false);
                format.args.push_back(parse_expression());
            }
            if (!is_punct("}")) {
                if (cur_.kind == Tok::End) {
                    syntax_error(pos, "unterminated format string; add a closing '\"'");
                }
                unexpected("'}' to close the interpolation (format specifiers are not "
                           "supported)");
            }
            // 이제 렉서는 '}' 바로 뒤에 있다. 리터럴 텍스트 스캔을 계속한다.
        }
    }

    Lexer lexer_;
    navigation::Syntax* locations_;
    formatting::Pieces* pieces_;
    std::vector<formatting::SyntaxNode>* items_ = nullptr;
    std::size_t last_item_token_end_ = 0;
    Token cur_;
    Position last_end_{};  // 가장 최근에 소비한 토큰의 배타적 끝
    bool last_closed_brace_ = false;  // 가장 최근에 소비한 토큰이 리터럴 '}'였다
    int depth_ = 0;
    bool allow_struct_literal_ = true;  // 괄호로 감싸지 않은 if/match/while 머리에서만 false다
    bool in_slice_index_ = false;
    std::optional<Position>* head_literal_ = nullptr;
    std::map<Position, bool> block_closures_;
    bool probe_ = false;
    int item_column_ = 1;      // 파싱 중인 선언의 열
    // 검사 모드 전용이다.
    std::vector<Diagnostic>* diagnostics_ = nullptr;
    std::size_t limit_ = 0;
    std::string groups_;       // 소비되었고 아직 열려 있는 '(', '['('#['에도 해당) 및 '{'
    std::size_t braces_ = 0;   // groups_ 안의 '{' 항목 수
    Position resumed_{0, 0};   // 건너뛰지 않고 줄 시작에서 취한 마지막 문장
    bool lost_ = false;        // 렉서가 서식 리터럴 안에 있는 채로 그 리터럴이 실패했다
    bool doc_omissions_ = false;
    const DocModules* doc_modules_ = nullptr;
    bool doc_constants_ = false;
    bool split_format_pieces_ = false;
};

// ---------------------------------------------------------------------------
// 프로젝트 매니페스트(.salproj)이다. 문법은 project.hpp를 참고한다.
// ---------------------------------------------------------------------------

[[noreturn]] void project_error(Position pos, std::string message) {
    throw Diagnostic{pos, "E_PROJECT", std::move(message)};
}

} // namespace

// 매니페스트도 소스 Lexer를 재사용해 주석·BOM 처리가 같다. 중복 키는 오류다.
project::Manifest project::parse(std::string_view source) {
    Lexer lexer(source);
    std::optional<std::string> entry, checks, requirements, runtime_backend, kcenon_adapters, report, report_format;
    for (Token key = lexer.next(); key.kind != Tok::End; key = lexer.next()) {
        std::optional<std::string>* slot = nullptr;
        if (key.kind == Tok::Ident) {
            if (key.text == "entry") slot = &entry;
            else if (key.text == "checks") slot = &checks;
            else if (key.text == "requirements") slot = &requirements;
            else if (key.text == "runtime_backend") slot = &runtime_backend;
            else if (key.text == "kcenon_adapters") slot = &kcenon_adapters;
            else if (key.text == "report") slot = &report;
            else if (key.text == "report_format") slot = &report_format;
        }
        if (!slot) {
            project_error(key.pos, key.kind == Tok::Ident
                ? "unknown manifest key '" + key.text +
                      "'; expected 'entry', 'checks', 'requirements', 'runtime_backend', 'kcenon_adapters', 'report', or 'report_format'"
                : "expected a manifest key ('entry', 'checks', 'requirements', 'runtime_backend', 'kcenon_adapters', 'report', or 'report_format'), found " +
                      describe(key));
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
        if (slot == &runtime_backend && value.text != "standalone" && value.text != "kcenon") {
            project_error(value.pos, "unknown runtime_backend '" + value.text + "'; expected 'standalone' or 'kcenon'");
        }
        if (slot == &report_format &&
            value.text != "json" && value.text != "markdown" && value.text != "html" &&
            value.text != "both" && value.text != "all") {
            project_error(value.pos,
                "unknown report_format '" + value.text + "'; expected 'json', 'markdown', 'html', 'both' or 'all'");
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
    manifest.runtime_backend = std::move(runtime_backend);
    manifest.kcenon_adapters = std::move(kcenon_adapters);
    manifest.report = std::move(report);
    manifest.report_format = std::move(report_format);
    return manifest;
}

Program parse(std::string_view source) {
    Program program;
    Parser(source).parse_program(program);
    return program;
}

Program parse(std::string_view source, std::uint32_t file, bool doc_omissions, const DocModules* doc_modules,
              bool doc_constants) {
    Program program;
    Parser(source, nullptr, nullptr, file, nullptr, doc_omissions, doc_modules, doc_constants).parse_program(program);
    return program;
}

Program parse_for_check(std::string_view source, std::vector<Diagnostic>& diagnostics, std::size_t limit,
                        bool doc_omissions, const DocModules* doc_modules) {
    Program program;
    Parser parser(source, diagnostics, limit, doc_omissions, doc_modules);
    try { parser.check_program(program); }
    catch (const Stop&) { /* 한도에 도달했거나 나머지를 건전하게 렉싱할 수 없다 */ }
    return program;
}

formatting::Pieces formatting::parse_pieces(std::string_view source) {
    Program program;
    Pieces pieces;
    Parser(source, nullptr, &pieces).parse_program(program);
    return pieces;
}

std::string formatting::mask_non_code(std::string_view source) {
    std::string masked(source);
    Pieces pieces;
    Program program;
    std::vector<Diagnostic> diagnostics;
    Parser parser(source, diagnostics, 100000, false, nullptr, &pieces, true);
    try { parser.check_program(program); }
    catch (const Stop&) {}

    std::size_t max_covered = 0;
    auto blank_range = [&](std::size_t lo, std::size_t hi) {
        lo = std::min(lo, masked.size());
        hi = std::min(hi, masked.size());
        for (std::size_t i = lo; i < hi; ++i) {
            if (masked[i] != '\n' && masked[i] != '\r') masked[i] = ' ';
        }
    };
    for (const Piece& p : pieces) {
        if (p.end > max_covered && p.end <= masked.size()) max_covered = p.end;
        if (p.role == Role::LineComment || p.role == Role::BlockComment ||
            p.role == Role::String || p.role == Role::Unit) {
            blank_range(p.begin, p.end);
        }
    }

    if (max_covered < masked.size()) {
        enum class TailState { Code, LineComment, BlockComment, StringLit, CharLit };
        TailState tst = TailState::Code;
        int tail_depth = 0;
        for (std::size_t i = max_covered; i < masked.size(); ++i) {
            const char c = masked[i];
            const char next = (i + 1 < masked.size()) ? masked[i + 1] : '\0';
            switch (tst) {
            case TailState::LineComment:
                if (c == '\n') tst = TailState::Code;
                else if (c != '\r') masked[i] = ' ';
                break;
            case TailState::BlockComment:
                if (c == '/' && next == '*') {
                    blank_range(i, i + 2);
                    ++i;
                    ++tail_depth;
                } else if (c == '*' && next == '/') {
                    blank_range(i, i + 2);
                    ++i;
                    if (--tail_depth == 0) tst = TailState::Code;
                } else if (c != '\n' && c != '\r') {
                    masked[i] = ' ';
                }
                break;
            case TailState::StringLit:
                if (c != '\n' && c != '\r') masked[i] = ' ';
                if (c == '\\' && i + 1 < masked.size()) {
                    ++i;
                    if (masked[i] != '\n' && masked[i] != '\r') masked[i] = ' ';
                } else if (c == '"') {
                    tst = TailState::Code;
                }
                break;
            case TailState::CharLit:
                if (c == '\n' || c == '\r') {
                    tst = TailState::Code;
                    break;
                }
                masked[i] = ' ';
                if (c == '\\' && i + 1 < masked.size() && next != '\n' && next != '\r') {
                    masked[++i] = ' ';
                } else if (c == '\'') {
                    tst = TailState::Code;
                }
                break;
            case TailState::Code:
                if (c == '/' && next == '/') {
                    blank_range(i, i + 2);
                    ++i;
                    tst = TailState::LineComment;
                } else if (c == '/' && next == '*') {
                    blank_range(i, i + 2);
                    ++i;
                    tail_depth = 1;
                    tst = TailState::BlockComment;
                } else if (c == '"') {
                    masked[i] = ' ';
                    tst = TailState::StringLit;
                } else if (c == '\'') {
                    masked[i] = ' ';
                    tst = TailState::CharLit;
                }
                break;
            }
        }
    }
    return masked;
}

formatting::ConcreteSyntax formatting::parse_concrete(std::string_view source) {
    ConcreteSyntax result{std::string(source), {}, {{SyntaxKind::File, 0, source.size(), std::nullopt}}};
    const std::string_view text = result.source;
    Pieces pieces;
    std::vector<SyntaxNode> items;
    Program program;
    Parser(text, nullptr, &pieces, 0, &items).parse_program(program);

    // 토큰을 해석하는 파서의 역할 표지를 쓴다. < 비교, 인덱스,
    // 블록과 레코드 중괄호 등을 문자 모양만으로 혼동하지 않는다.
    struct Open {
        std::size_t node;
        std::string_view delimiter;
    };
    std::vector<Open> open;
    std::size_t next_item = 0;
    std::size_t item = 0;
    std::size_t offset = 0;
    if (result.source.starts_with("\xEF\xBB\xBF")) {
        result.leaves.push_back({0, 3, Role::ByteOrderMark});
        offset = 3;
    }
    result.leaves.reserve(pieces.size());
    for (const Piece& piece : pieces) {
        if (offset < piece.begin) result.leaves.push_back({offset, piece.begin, Role::Whitespace});
        result.leaves.push_back(piece);
        offset = piece.end;
        if (next_item < items.size() && piece.begin == items[next_item].begin) {
            item = result.nodes.size();
            result.nodes.push_back(items[next_item++]);
            result.nodes.back().parent = 0;
        }
        const auto raw = text.substr(piece.begin, piece.end - piece.begin);
        if (raw == ")" || raw == "]" || raw == "}" || piece.role == Role::GenericClose) {
            if (open.empty() || open.back().delimiter != raw)
                throw std::logic_error("unbalanced concrete syntax");
            result.nodes[open.back().node].end = piece.end;
            open.pop_back();
        }
        const auto enter = [&](SyntaxKind kind, std::string_view delimiter) {
            const auto parent = open.empty() ? item : open.back().node;
            open.push_back({result.nodes.size(), delimiter});
            result.nodes.push_back({kind, piece.begin, 0, parent});
        };
        if (raw == "(")
            enter(piece.role == Role::GroupOpen ? SyntaxKind::Grouping : SyntaxKind::Parentheses, ")");
        else if (raw == "[" || raw == "#[" || raw == "#![")
            enter((raw == "#[" || raw == "#![") ? SyntaxKind::Attribute :
                  piece.role == Role::IndexOpen ? SyntaxKind::Index : SyntaxKind::Brackets, "]");
        else if (raw == "{")
            enter(piece.role == Role::BlockOpen ? SyntaxKind::Block : SyntaxKind::Braces, "}");
        else if (piece.role == Role::GenericOpen)
            enter(SyntaxKind::Generic, ">");
        if (piece.end == result.nodes[item].end) item = 0;
    }
    if (!open.empty() || next_item != items.size()) throw std::logic_error("unclosed concrete syntax");
    if (offset < source.size()) result.leaves.push_back({offset, source.size(), Role::Whitespace});
    return result;
}

Program navigation::parse_document(std::string_view source, Syntax& locations) {
    Program program;
    try { Parser(source, &locations).parse_program(program); }
    catch (const Diagnostic&) { /* 완료된 선언은 여전히 이 편집에 속한다. */ }
    return program;
}

Expr parse_expression(std::string_view source) {
    return Parser(source).single_expression();
}

TypeExpr parse_type_expr(std::string_view source) {
    return Parser(source).single_type();
}

Statement parse_repl_cell(std::string_view source) {
    return Parser(source).repl_cell();
}

} // namespace salus
