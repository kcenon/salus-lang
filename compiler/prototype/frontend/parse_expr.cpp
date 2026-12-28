#include "parse_internal.hpp"

namespace salus::parse_detail {

bool Parser::parse_statement(std::vector<Statement>& body, bool cell) {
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

bool Parser::block_structure_form() const {
    Lexer probe = lexer_;
    if (probe.next().kind != Tok::Ident) return false;
    const Token suffix = probe.next();
    return suffix.kind == Tok::Punct &&
        (suffix.text == ";" || (doc_omissions_ && suffix.text == "{" && omission_after_open(probe)));
}

bool Parser::local_async_function() const {
    if (!is_word("async")) return false;
    Lexer probe = lexer_;
    const Token token = probe.next();
    return token.kind == Tok::Ident && token.text == "fn";
}

bool Parser::single_type_cast_argument() const {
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

TypeExpr Parser::parse_type(bool in_cast) {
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

TypeExpr Parser::parse_type_atom(bool in_cast) {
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

bool Parser::next_is_path_separator() const {
    Lexer probe = lexer_;
    const Token next = probe.next();
    return next.kind == Tok::Punct && next.text == "::";
}

std::string Parser::expect_type_path(std::string_view context) {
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

TypeExpr Parser::parse_named_type(bool in_cast, std::string_view context) {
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

std::string Parser::expect_kcd_edition() {
    if (cur_.kind != Tok::Number || !std::ranges::all_of(cur_.text, is_digit))
        unexpected("a decimal KCD edition");
    std::string edition = cur_.text;
    advance();
    return edition;
}

std::string Parser::expect_array_length(std::string_view what) {
    if (cur_.kind != Tok::Number || !std::all_of(cur_.text.begin(), cur_.text.end(), is_digit)) {
        unexpected("a nonnegative decimal length for the " + std::string(what));
    }
    std::string length = cur_.text;
    advance();
    return length;
}

std::string Parser::parse_unit() {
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

bool Parser::is_assignment_op() const {
    return cur_.kind == Tok::Punct &&
           (cur_.text == "=" || cur_.text == "+=" || cur_.text == "-=" || cur_.text == "*=" ||
            cur_.text == "/=" || cur_.text == "%=" || cur_.text == "&=" || cur_.text == "|=" ||
            cur_.text == "^=");
}

bool Parser::is_shift_assign_op() const {
    if (!is_punct("<") && !is_punct(">")) return false;
    const std::string_view expected_next = is_punct("<") ? "<=" : ">=";
    Lexer probe = lexer_;
    const Token next = probe.next();
    return next.kind == Tok::Punct && next.text == expected_next && !next.spaced;
}

Expr Parser::parse_expression() {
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

Expr Parser::parse_pipe() {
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

void Parser::insert_pipe_argument(Expr& target, Expr input) {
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

bool Parser::is_range_op() const { return cur_.kind == Tok::Punct && is_range_operator(cur_.text); }

Expr Parser::parse_range() {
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

Expr Parser::parse_disjunction() {
    Expr left = parse_conjunction();
    while (is_punct("||")) {
        const Position pos = cur_.pos;
        advance();
        Expr right = parse_conjunction();
        left = make_binary("||", pos, std::move(left), std::move(right));
    }
    return left;
}

Expr Parser::parse_conjunction() {
    Expr left = parse_comparison();
    while (is_punct("&&")) {
        const Position pos = cur_.pos;
        advance();
        Expr right = parse_comparison();
        left = make_binary("&&", pos, std::move(left), std::move(right));
    }
    return left;
}

Expr Parser::make_node(Expr::Kind kind, Position pos, std::string text) {
    return Expr{kind, pos, std::move(text), {}, {}, 1, {}, {}, {}};
}

bool Parser::is_comparison_op() const {
    return cur_.kind == Tok::Punct && is_comparison(cur_.text) && !is_shift_assign_op();
}

Expr Parser::parse_comparison() {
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

Expr Parser::parse_coalesce() {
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

bool Parser::is_shift_op(std::string_view ch) const {
    if (!is_punct(ch)) return false;
    Lexer probe = lexer_;
    const Token next = probe.next();
    return next.kind == Tok::Punct && next.text == ch && !next.spaced;
}

Expr Parser::parse_bitor() {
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

Expr Parser::parse_bitxor() {
    Expr left = parse_bitand();
    while (is_punct("^")) {
        const Position pos = cur_.pos;
        advance();
        Expr right = parse_bitand();
        left = make_binary("^", pos, std::move(left), std::move(right));
    }
    return left;
}

Expr Parser::parse_bitand() {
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

Expr Parser::parse_shift() {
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

Expr Parser::parse_block_expr(std::string_view what) {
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

Expr Parser::parse_conditional() {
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

Expr Parser::parse_for() {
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

Expr Parser::parse_loop() {
    const Position pos = cur_.pos;
    DepthGuard guard(*this, pos);
    advance();  // 'loop'
    Expr node = make_node(Expr::Kind::Loop, pos, {});
    if (!is_punct("{")) unexpected("'{' to open the loop block");
    node.args.push_back(parse_block_expr("loop block"));
    seal(node);
    return node;
}

Expr Parser::parse_jump() {
    const bool is_break = is_word("break");
    Expr node = make_node(is_break ? Expr::Kind::Break : Expr::Kind::Continue, cur_.pos, {});
    DepthGuard guard(*this, cur_.pos);
    advance();
    if (is_break && begins_break_value()) node.args.push_back(parse_expression());
    seal(node);
    return node;
}

Expr Parser::parse_return() {
    Expr node = make_node(Expr::Kind::Return, cur_.pos, {});
    DepthGuard guard(*this, cur_.pos);
    advance();
    if (begins_operand() || is_range_op() || is_punct("|") || is_punct("||"))
        node.args.push_back(parse_expression());
    seal(node);
    return node;
}

bool Parser::begins_break_value() const { return begins_operand() || is_range_op(); }

bool Parser::begins_operand() const {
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

std::vector<Pattern> Parser::parse_alternatives() {
    std::vector<Pattern> patterns;
    patterns.push_back(parse_pattern());
    while (is_punct("|")) {
        mark(formatting::Role::PatternOr);
        advance();
        patterns.push_back(parse_pattern());
    }
    return patterns;
}

void Parser::reject_pattern_guard(std::string_view construct) {
    if (is_word("if")) {
        syntax_error(cur_.pos, "pattern guards are only supported on match arms, not in " +
                                   std::string(construct) + "; test the condition inside "
                                   "the block instead");
    }
}

std::int32_t Parser::pattern_integer() {
    const Position pos = cur_.pos;
    const bool negative = is_punct("-");
    if (negative) { mark(formatting::Role::Prefix); advance(); }
    if (cur_.kind != Tok::Number || !is_integer_literal(cur_.text))
        unexpected("an i32 integer literal in the match pattern");
    const auto value = parse_i32_literal(cur_.text, negative, pos);
    advance();
    return value;
}

Pattern Parser::parse_pattern(int depth) {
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

std::uint32_t Parser::decode_single_utf8_scalar(std::string_view utf8) {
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

Pattern Parser::parse_variant_pattern(int depth) {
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

Pattern Parser::payload_pattern(int depth) {
    if (is_range_op()) {
        syntax_error(cur_.pos, "'..' is only supported as the last entry of a record "
                               "pattern, e.g. Type::Variant { field, .. }");
    }
    return parse_pattern(depth);
}

Expr Parser::parse_match() {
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

void Parser::seal(Expr& expr) {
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

Expr Parser::make_binary(std::string op, Position pos, Expr left, Expr right) {
    Expr expr = make_node(Expr::Kind::Binary, pos, std::move(op));
    expr.args.push_back(std::move(left));
    expr.args.push_back(std::move(right));
    seal(expr);
    return expr;
}

Expr Parser::parse_additive() {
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

Expr Parser::parse_multiplicative() {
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

Expr Parser::parse_cast() {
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

Expr Parser::parse_unary() {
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

Expr Parser::parse_question(Expr result) {
    Expr propagate = make_node(Expr::Kind::Propagate, cur_.pos, {});
    advance();
    propagate.args.push_back(std::move(result));
    seal(propagate);
    return propagate;
}

Expr Parser::parse_postfix(bool* ends_in_call) {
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

Expr Parser::parse_postfix_tail(Expr receiver, bool* ends_in_call, bool parenthesized) {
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

Expr Parser::parse_member(Expr receiver, bool allow_tuple_index) {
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

bool Parser::argument_label() const {
    if (cur_.kind != Tok::Ident || is_reserved(cur_.text)) return false;
    Lexer lookahead = lexer_;
    try {
        const Token next = lookahead.next();
        return next.kind == Tok::Punct && next.text == ":";
    } catch (const Diagnostic&) { return false; }
}

void Parser::parse_arguments(Expr& call) {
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

bool Parser::async_closure_start() const {
    if (!is_word("async")) return false;
    Lexer probe = lexer_;
    try {
        const Token next = probe.next();
        return next.kind == Tok::Punct && (next.text == "|" || next.text == "||");
    } catch (const Diagnostic&) { return false; }
}

bool Parser::async_move_start() const {
    if (!is_word("async")) return false;
    Lexer probe = lexer_;
    try {
        const Token moving = probe.next();
        const Token opening = probe.next();
        return moving.kind == Tok::Ident && moving.text == "move" &&
            opening.kind == Tok::Punct && opening.text == "{";
    } catch (const Diagnostic&) { return false; }
}

Expr Parser::parse_async_move() {
    Expr future = make_node(Expr::Kind::AsyncMove, cur_.pos, {});
    advance(); // async
    advance(); // move
    parse_block(future.body, "async move body");
    seal(future);
    return future;
}

Expr Parser::parse_closure(bool moving, bool asynchronous) {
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

Expr Parser::parse_primary(bool pipe_target) {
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

Expr Parser::parse_array() {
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

Expr Parser::parse_path(bool pipe_target) {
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

bool Parser::inline_task_binder(const Expr& expr) {
    return expr.kind == Expr::Kind::Closure && expr.task_binder_block.has_value();
}

void Parser::append_task_body(Expr& node, Expr binder) {
    node.text = binder.params.front().name;
    if (locations_) locations_->names.emplace(node.pos, binder.params.front().pos);
    Expr body = make_node(Expr::Kind::Block, *binder.task_binder_block, {});
    body.body = std::move(binder.body);
    body.omitted_block = binder.omitted_block;
    seal(body);
    node.args.push_back(std::move(body));
}

Expr Parser::parse_task_scope(Position pos, const std::string& path, bool pipe_target) {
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

bool Parser::brace_opens_named_initializer() const {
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

Expr Parser::parse_construct(Position pos, std::string name) {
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

Expr Parser::parse_format() {
    Expr format = diagnostics_ ? checked_format_literal() : format_literal();
    cur_.kind = Tok::FormatStart;  // 리터럴을 소비한다: 구멍의 '}'는 그 안에 있다
    advance();  // 닫는 따옴표 뒤의 토큰
    return format;
}

Expr Parser::checked_format_literal() {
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

Expr Parser::format_literal() {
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

} // namespace salus::parse_detail
