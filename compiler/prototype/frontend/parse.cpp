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
#include "parse_internal.hpp"

namespace salus {
namespace parse_detail {

Expr Parser::single_expression() {
    Expr expr = parse_expression();
    if (cur_.kind != Tok::End) unexpected("end of expression");
    return expr;
}

TypeExpr Parser::single_type() {
    TypeExpr type = parse_type();
    if (cur_.kind != Tok::End) unexpected("end of type");
    return type;
}

Statement Parser::repl_cell() {
    std::vector<Statement> statements;
    parse_statement(statements, true);
    if (cur_.kind != Tok::End) unexpected("end of REPL cell");
    return std::move(statements.front());
}

void Parser::parse_program(Program& program) {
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

void Parser::parse_after_module(Program& program) {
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

void Parser::check_program(Program& program) {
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

void Parser::parse_module_attribute(Program& program) {
    const Position attr_pos = cur_.pos;
    advance(); // '#!['
    if (is_word("hal_approved")) {
        advance();
        expect_punct("]", "to close module attribute");
        if (program.hal_approved) {
            syntax_error(attr_pos, "duplicate #![hal_approved] attribute");
        }
        program.hal_approved = true;
        program.hal_approved_pos = attr_pos;
        return;
    }
    if (!is_word("safety_class")) {
        syntax_error(cur_.pos, "unknown module attribute; supported: #![safety_class(A|B|C)], #![hal_approved]");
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

void Parser::parse_module(Program& program) {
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

bool Parser::begins_import() const {
    if (is_word("import")) return true;
    if (!is_word("export")) return false;
    Lexer probe = lexer_;
    try {
        const Token next = probe.next();
        return next.kind == Tok::Ident && next.text == "import";
    }
    catch (const Diagnostic&) { return false; }
}

void Parser::parse_import(Program& program) {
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

void Parser::require_declaration(const Program& program) const {
    if (cur_.kind == Tok::End && std::ranges::none_of(program.imports, [](const Import& i) { return !i.reexports.empty(); })) {
        syntax_error(cur_.pos, "expected at least one function declaration "
                               "('fn name() { ... }')");
    }
}

std::string Parser::attribute_id() {
    if (cur_.kind != Tok::String) unexpected("a quoted trace ID");
    if (!valid_trace_id(cur_.text))
        syntax_error(cur_.pos, "trace IDs must start with an ASCII letter or digit and contain only letters, digits, '-', '_' or '.'");
    std::string id = cur_.text;
    advance();
    return id;
}

void Parser::function_attribute(Function& fn, StructAttributes& attrs) {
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

void Parser::parse_item(Program& program) {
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

void Parser::parse_extern_block(Program& program, bool exported) {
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

bool Parser::should_emit_derive_clone_call(const TypeExpr& type) {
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

void Parser::expand_struct_derives(const Structure& structure, std::vector<Function>& associated) {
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

bool Parser::begins_item() const {
    return is_punct("#[") || is_word("fn") || is_word("struct") || is_word("enum") ||
           is_word("const") || is_word("type") || is_word("concept") || is_word("impl") ||
           is_word("export") || is_word("async") || is_word("constexpr");
}

ConceptDecl Parser::parse_concept(Position start, bool exported) {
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

ImplDecl Parser::parse_impl(Position start, std::vector<Function>& methods) {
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

Constant Parser::parse_module_constant(Position start, bool exported, bool is_test_only) {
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

void Parser::skip_document_token() {
    if (cur_.kind != Tok::FormatStart) { advance(); return; }
    // 보간 내부에 나타나는 식별자를 인덱싱하지 않고 보간을 건너뛴다.
    Parser skip = *this;
    skip.locations_ = nullptr;
    skip.parse_format();
    lexer_ = skip.lexer_;
    cur_ = std::move(skip.cur_);
}

void Parser::skip_broken_item() {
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

Parser::Nesting Parser::nesting() const { return {groups_.size(), braces_}; }

void Parser::track_group() {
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

void Parser::record(const Diagnostic& d) {
    if (diagnostics_->empty() || diagnostics_->back().pos < d.pos) diagnostics_->push_back(d);
    if (diagnostics_->size() >= limit_ || lost_) throw Stop{};
}

void Parser::report(const Diagnostic& d) {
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

void Parser::skip_advance() {
    for (;;) {
        try { advance(); return; }
        catch (const Diagnostic& d) {
            if (lexer_.resume()) continue;
            record(d);
            throw Stop{};
        }
    }
}

void Parser::skip_token() {
    if (cur_.kind == Tok::FormatStart) {
        try { checked_format_literal(); }
        catch (const Diagnostic& d) { record(d); }  // lost_가 설정되었다: 여기서 멈춘다
        cur_.kind = Tok::FormatStart;  // 오래된 보간 '}'가 아니다
    }
    skip_advance();
}

bool Parser::at_item_boundary() const {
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

bool Parser::block_can_close(Position opening) {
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

bool Parser::at_block_item_boundary(Position opening) {
    return at_item_boundary() &&
        (!(is_word("fn") || is_word("async") || is_word("constexpr") || is_word("const") || is_word("type")) || !block_can_close(opening));
}

void Parser::recover_statement(const Diagnostic& d, Nesting inside, Position opening) {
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

void Parser::sync_statement(const Diagnostic& d, Nesting inside, Position opening) {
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

void Parser::skip_item(const Lexer& saved, const Token& first) {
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

void Parser::advance(bool split_digits, bool allow_unit_quote) {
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

void Parser::mark(formatting::Role role) {
    if (pieces_ && cur_.kind != Tok::End) pieces_->back().role = role;
}

void Parser::start_line(formatting::Before before) {
    if (pieces_ && cur_.kind != Tok::End) pieces_->back().before = before;
}

void Parser::finish_raw(std::size_t count, formatting::Role role) {
    if (!pieces_) return;
    pieces_->resize(count);
    pieces_->back().end = lexer_.offset();
    pieces_->back().role = role;
}

Position Parser::after_punctuation() const { return {cur_.pos.line, cur_.pos.column + 1}; }

void Parser::extent(Position key, Position start, Position end) {
    if (locations_) locations_->declarations.emplace(key, navigation::Span{start, end});
}

void Parser::name_at(Position key) {
    if (locations_) locations_->names.emplace(key, cur_.pos);
}

bool Parser::is_punct(std::string_view p) const {
    return cur_.kind == Tok::Punct && cur_.text == p;
}

bool Parser::is_word(std::string_view w) const {
    return cur_.kind == Tok::Ident && cur_.text == w;
}

[[noreturn]] void Parser::unexpected(std::string_view expected) const {
    syntax_error(cur_.pos,
                 "expected " + std::string(expected) + ", found " + describe(cur_));
}

void Parser::expect_punct(std::string_view p, std::string_view context) {
    if (!is_punct(p)) {
        unexpected("'" + std::string(p) + "' " + std::string(context));
    }
    if (p == "<") mark(formatting::Role::GenericOpen);
    advance();
}

std::string Parser::expect_name(std::string_view what) {
    if (cur_.kind != Tok::Ident) unexpected(what);
    if (is_reserved(cur_.text)) {
        syntax_error(cur_.pos, "'" + cur_.text + "' is a reserved keyword and cannot be "
                               "used as " + std::string(what) + "; choose another name");
    }
    std::string name = cur_.text;
    advance();
    return name;
}

std::string Parser::expect_frame() {
    return expect_type_path("a coordinate frame name");
}

void Parser::skip_trailing_comma() {
    if (is_punct(",")) advance();
}

void Parser::expect_close_angle(std::string_view context) {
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

std::string Parser::parse_dotted_name(std::string_view what, bool reexport, bool* selected,
                              Position* member) {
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

Structure Parser::parse_range_type(Position start) {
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

Structure Parser::parse_structure(Position start, std::vector<Function>* associated) {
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

Structure Parser::parse_enum(Position start) {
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

EnumVariant Parser::parse_variant() {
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

void Parser::parse_destructor(Structure& structure) {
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

void Parser::parse_function(Position start, Function& function) {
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
            if (bname == "Fn" && is_punct("<")) {
                DepthGuard guard(*this, cur_.pos);
                mark(formatting::Role::GenericOpen);
                advance();
                function.fn_bound_args.push_back(parse_type());
                while (is_punct(",")) {
                    advance();
                    if (is_punct(">") || is_punct(">>")) break;
                    function.fn_bound_args.push_back(parse_type());
                }
                expect_close_angle("to close the Fn bound type arguments");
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
                if (bname == "Fn" && is_punct("<")) {
                    DepthGuard guard(*this, cur_.pos);
                    mark(formatting::Role::GenericOpen);
                    advance();
                    static_cast<void>(parse_type());
                    while (is_punct(",")) {
                        advance();
                        if (is_punct(">") || is_punct(">>")) break;
                        static_cast<void>(parse_type());
                    }
                    expect_close_angle("to close the Fn bound type arguments");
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

std::optional<Position> Parser::omitted_block() const {
    if (!doc_omissions_ || !is_punct("{")) return std::nullopt;
    return omission_after_open(lexer_);
}

std::optional<Position> Parser::omission_after_open(Lexer probe) {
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

Position Parser::consume_omitted_block() {
    advance(); // {
    advance(); // ..
    advance(); // .
    const Position end = after_punctuation();
    advance(); // }
    return end;
}

Contract Parser::parse_contract() {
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

bool Parser::next_is_single_colon() const {
    Lexer probe = lexer_;
    const Token next = probe.next();
    return next.kind == Tok::Punct && next.text == ":";
}

Position Parser::parse_block(std::vector<Statement>& body, std::string_view what) {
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

PlaintextAllow Parser::parse_plaintext_allow() {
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

Expr Parser::parse_unsafe_block(std::optional<std::string> rationale, Position start_pos) {
    if (!is_word("unsafe")) unexpected("'unsafe' block after #[safety(...)]");
    advance();  // 'unsafe'
    Expr block = parse_block_expr("unsafe block");
    block.pos = start_pos;
    block.is_unsafe = true;
    if (rationale) block.safety_rationale = std::move(*rationale);
    return block;
}

Expr Parser::parse_safety_unsafe() {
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

std::string Parser::peek_attribute_name() const {
    if (!is_punct("#[")) return {};
    Lexer probe = lexer_;
    try {
        const Token next = probe.next();
        if (next.kind == Tok::Ident) return next.text;
    } catch (const Diagnostic&) {
    }
    return {};
}

std::int64_t Parser::parse_bounded_loop_attr() {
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

} // namespace parse_detail

namespace {
using namespace salus::parse_detail;

// ---------------------------------------------------------------------------
// 프로젝트 매니페스트(.salproj)이다. 문법은 project.hpp를 참고한다.
// ---------------------------------------------------------------------------

[[noreturn]] void project_error(Position pos, std::string message) {
    throw Diagnostic{pos, "E_PROJECT", std::move(message)};
}

} // namespace

using namespace salus::parse_detail;


// 매니페스트도 소스 Lexer를 재사용해 주석·BOM 처리가 같다. 중복 키는 오류다.
project::Manifest project::parse(std::string_view source) {
    Lexer lexer(source);
    std::optional<std::string> entry, checks, requirements, runtime_backend, kcenon_adapters, report, report_format;
    std::map<std::string, std::string> pinned_data;
    for (Token key = lexer.next(); key.kind != Tok::End; key = lexer.next()) {
        if (key.kind == Tok::Ident && key.text == "data") {
            const Token rel = lexer.next();
            if (rel.kind != Tok::String) {
                project_error(rel.pos, "expected a double-quoted relative path after 'data', found " + describe(rel));
            }
            if (rel.text.empty() || rel.text.find('\0') != std::string::npos ||
                rel.text.find("://") != std::string::npos) {
                project_error(rel.pos, "invalid manifest 'data' path '" + rel.text + "'; network URIs and NUL bytes are forbidden [CL-40]");
            }
            const std::filesystem::path dp(rel.text);
            if (dp.is_absolute()) {
                project_error(rel.pos, "manifest 'data' path '" + rel.text + "' must be relative [CL-40]");
            }
            for (const auto& part : dp) {
                if (part == "..") {
                    project_error(rel.pos, "manifest 'data' path '" + rel.text + "' cannot escape the project directory [CL-40]");
                }
            }
            if (pinned_data.contains(rel.text)) {
                project_error(rel.pos, "duplicate manifest 'data' path '" + rel.text + "'");
            }
            const Token kw = lexer.next();
            if (kw.kind != Tok::Ident || kw.text != "sha256") {
                project_error(kw.pos, "expected 'sha256' after manifest 'data' path, found " + describe(kw));
            }
            const Token hex = lexer.next();
            const bool valid_sha = hex.kind == Tok::String && hex.text.size() == 64 &&
                std::ranges::all_of(hex.text, [](char c) {
                    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
                });
            if (!valid_sha) {
                project_error(hex.pos, "expected a 64-character lowercase hex sha256 digest after 'sha256' [CL-40]");
            }
            const Token end = lexer.next();
            if (end.kind != Tok::Punct || end.text != ";") {
                project_error(end.pos, "expected ';' after manifest 'data' declaration, found " + describe(end));
            }
            pinned_data.emplace(rel.text, hex.text);
            continue;
        }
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
                      "'; expected 'entry', 'checks', 'requirements', 'runtime_backend', 'kcenon_adapters', 'report', 'report_format', or 'data'"
                : "expected a manifest key ('entry', 'checks', 'requirements', 'runtime_backend', 'kcenon_adapters', 'report', 'report_format', or 'data'), found " +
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
    manifest.pinned_data = std::move(pinned_data);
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
