#pragma once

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

namespace salus::parse_detail {

constexpr int kMaxNesting = 200;
constexpr int kMaxTreeHeight = 1000;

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

    Expr single_expression();

    TypeExpr single_type();

    Statement repl_cell();

    // 파일이 선언으로 바로 시작하면 나머지가 온전히 파싱되는지 먼저 확인한다. 이 경우에만 편집기에 모듈 선언을 추가할 위치를 제공한다.
    void parse_program(Program& program);

    void parse_after_module(Program& program);

    // 검사 모드에서는 import, 선언, 문장의 구문 오류를 기록한 뒤 다음 항목부터 파싱을 재개한다.
    void check_program(Program& program);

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

    void parse_module_attribute(Program& program);

    void parse_module(Program& program);

    bool begins_import() const;

    void parse_import(Program& program);

    void require_declaration(const Program& program) const;
    std::string attribute_id();

    struct StructAttributes {
        std::vector<FieldName> derives;
        bool repr_c = false;
        std::optional<Position> repr_pos{};
    };

    void function_attribute(Function& fn, StructAttributes& attrs);

    void parse_item(Program& program);

    void parse_extern_block(Program& program, bool exported);

    static bool should_emit_derive_clone_call(const TypeExpr& type);

    // 격리된 컴파일 시점 derive 확장기: 파일·네트워크·외부 I/O 없이 순수 AST 변환만 수행한다(최대 256필드).
    static void expand_struct_derives(const Structure& structure, std::vector<Function>& associated);

    bool begins_item() const;

    ConceptDecl parse_concept(Position start, bool exported);

    ImplDecl parse_impl(Position start, std::vector<Function>& methods);

    Constant parse_module_constant(Position start, bool exported, bool is_test_only = false);

    void skip_document_token();

    // 알려진 어휘 경계에서 다시 시작한다. 속성 스택 전체를 소비하여
    // 깨진 선언이 마지막 속성만 가진 채 다시 나타나지 않게 한다.
    void skip_broken_item();

    // ----- 검사 모드 복구 ---------------------------------------------
    //
    // 복구 지점은 모든 블록의 문장, 각 선언, 그리고 module 및 import 선언이다.
    // advance()는 소비되었지만 아직 열려 있는 구분자를 groups_에 유지하므로,
    // 재동기화 시 깨진 구문이 어떤 그룹을 열어 둔 채 남겼는지 알 수 있다.
    // 건너뛴 텍스트는 복구할 수 없는 어휘 오류를 제외하면 다시 보고되지 않으며,
    // 포맷 리터럴 내부의 오류 뒤에 오는 것(렉서가 그 안에 있다)은 아무것도 검사하지 않는다.

    struct Nesting { std::size_t groups, braces; };
    Nesting nesting() const;

    void track_group();

    // 위치마다 진단을 하나씩 소스 순서대로 유지하고, 한도에서 멈춘다.
    void record(const Diagnostic& d);

    void report(const Diagnostic& d);

    void skip_advance();

    // 포맷 리터럴은 보간을 포함하여 하나의 토큰으로 건너뛴다.
    // 오류 복구 도중에는 보간 문자열 안의 진단도 모은 뒤 다음 토큰으로 진행한다. 다음 선언의 진단까지 얻기 위한 경로다.
    void skip_token();

    // 복구 중인 선언보다 더 오른쪽에 있지 않은 줄을 시작하는 선언 키워드는
    // '}'가 빠진 뒤 다음 선언을 시작할 가능성이 가장 높다.
    bool at_item_boundary() const;

    // 새 줄에서 바깥 선언과 같은 열이나 그 왼쪽에 fn, async fn, const가 나오면 현재 블록을
    // 닫을 중괄호가 있는지 확인한다. 리터럴과 주석 안의 중괄호는 세지 않는다. 같은 탐색에서
    // 만난 중첩 블록의 결과도 기록한다. 토큰을 건너뛰지 못하면 실제 파서가 진단하도록 맡긴다.
    bool block_can_close(Position opening);

    // 줄과 열은 복구 단서다. 닫는 중괄호가 있으면 지역 함수와 상수도 블록에 속한다.
    bool at_block_item_boundary(Position opening);

    // `inside`는 복구 중인 블록의 여는 중괄호 바로 뒤의 중첩 상태이다.
    void recover_statement(const Diagnostic& d, Nesting inside, Position opening);

    // 깨진 문장을 끝내는 ';'까지 건너뛰거나, 문장만 시작하는 단어, 블록의 '}' 또는
    // 다음 선언 직전까지 건너뛴다.  블록을 감싸는 그룹을 닫는 ')'나 ']'는
    // 블록에 '}'가 빠졌다는 신호이므로 바깥 문장의 복구 절차에 맡긴다.
    void sync_statement(const Diagnostic& d, Nesting inside, Position opening);

    // skip_broken_item과 같이 선언의 첫 토큰에서 다시 시작하지만,
    // '}'가 빠져 그 안에 남겨진 선언에서도 멈춘다.
    void skip_item(const Lexer& saved, const Token& first);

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

    void advance(bool split_digits = false, bool allow_unit_quote = false);

    void mark(formatting::Role role);

    void start_line(formatting::Before before);

    // 이스케이프, 보간, UCUM 트리비아를 포함한 리터럴 철자 전체를 유지한다.
    void finish_raw(std::size_t count, formatting::Role role);

    Position after_punctuation() const;

    void extent(Position key, Position start, Position end);

    void name_at(Position key);

    bool is_punct(std::string_view p) const;

    bool is_word(std::string_view w) const;

    [[noreturn]] void unexpected(std::string_view expected) const;

    void expect_punct(std::string_view p, std::string_view context);

    // 예약되지 않은 식별자를 소비한다.
    std::string expect_name(std::string_view what);

    std::string expect_frame();

    // 비어 있지 않은 제네릭 목록의 선택적 후행 ','를 소비한다; 그 뒤
    // 호출자가 닫는 '>'를 요구한다.
    void skip_trailing_comma();

    // 제네릭 목록을 닫는 '>'를 요구한다.  여기서 '>=' 토큰은
    // '>'와 뒤따르는 '='(인접한 '='가 하나 더 있으면 '==')로 나뉘므로,
    // '>='가 단일 토큰이 된 지금도 `let p: Phi<str>=x;`가 계속 동작한다.
    void expect_close_angle(std::string_view context);

    std::string parse_dotted_name(std::string_view what, bool reexport = false, bool* selected = nullptr,
                                  Position* member = nullptr);

    // ----- 선언 ----------------------------------------------------

    // `struct Name;` 또는 `struct Name { members }`를 파싱한다.  현재 토큰은
    // 'struct' 키워드이다(있다면 'export'는 이미 소비되었다).
    Structure parse_range_type(Position start);

    Structure parse_structure(Position start, std::vector<Function>* associated = nullptr);

    // `enum Name { variants }`를 구문 분석한다.  현재 토큰은 'enum'
    // 키워드다(있었다면 'export'는 이미 소비되었다).  변형과 필드 이름의 중복은
    // 여기서 검사하지 않으며, 그 규칙은 검사기가 맡는다.
    Structure parse_enum(Position start);

    // `Name`, `Name(T, ...)` 또는 `Name { field: T, ... }` 변형 하나를 구문 분석한다.
    // 튜플 칸은 이름이 비어 있고 자기 타입 위치에 놓인 매개변수다.
    EnumVariant parse_variant();

    // 구조체 `structure` 안의 `~Name() { ... }`를 구문 분석한다.  현재 토큰은
    // '~'다.
    void parse_destructor(Structure& structure);

    // 현재 토큰은 'fn' 키워드다(있었다면 'export'는 이미 소비되었다).
    void parse_function(Position start, Function& function);

    // 문서 모드에서 허용한 본문 전체의 생략만 위치를 AST에 남겨 빈 본문과 구별한다.
    // 다른 위치의 점 세 개는 일반 구문 분석 경로에서 처리한다.
    std::optional<Position> omitted_block() const;

    // 복사한 렉서에서 붙어 있는 '..'와 '.' 뒤에 바로 닫는 토큰이 있는지 확인한다.
    // 미리 보기는 실제 파서의 위치나 오류 복구 상태에 영향을 주지 않는다.
    static std::optional<Position> omission_after_open(Lexer probe);

    Position consume_omitted_block();

    // `pre(expr)`, `post(expr)` 또는 `post(name: expr)` 절 하나를 구문 분석한다.  현재
    // 토큰은 문맥 키워드 'pre' / 'post'다.
    Contract parse_contract();

    // cur_ 다음 토큰이 단일 ':'('::'가 아님)인지 알려 주며, 입력을 소비하지 않도록
    // 렉서 사본으로 그 토큰을 어휘 분석한다.  cur_가 식별자일 때,
    // 즉 렉서가 일반 토큰 모드에 있을 때만 유효하다.
    bool next_is_single_colon() const;

    Position parse_block(std::vector<Statement>& body, std::string_view what);

    // `#[allow(plaintext, risk = "...", phi = "...", reason = "...")]` 속성을 구문 분석한다.
    PlaintextAllow parse_plaintext_allow();

    // `#[safety("...")] unsafe { ... }` 또는 `unsafe { ... }` 블록을 구문 분석한다.
    Expr parse_unsafe_block(std::optional<std::string> rationale, Position start_pos);

    Expr parse_safety_unsafe();

    std::string peek_attribute_name() const;

    std::int64_t parse_bounded_loop_attr();

    // 구문 분석한 문장이 꼬리 식이었으면 true를 반환한다.
    bool parse_statement(std::vector<Statement>& body, bool cell = false);

    // 블록의 구조체 항목은 표지 타입과 문서의 생략된 본문만 지원한다. 다른 형태를
    // 여기서 소비하면 실제 구문 오류의 위치가 구조체 파싱 경로로 옮겨 간다.
    bool block_structure_form() const;

    bool local_async_function() const;

    // ----- 타입 -----------------------------------------------------------

    // 단순한 이름에 대한 'as' 뒤의 '<'는 값 비교일 수도 있다.
    // 비교를 소비하지 않고 구분된 타입 인수를 인식한다.
    bool single_type_cast_argument() const;

    TypeExpr parse_type(bool in_cast = false);

    TypeExpr parse_type_atom(bool in_cast);

    // cur_ 다음 토큰이 '::'인지 입력을 소비하지 않고 알려 준다. cur_가 식별자일 때만 유효하다.
    bool next_is_path_separator() const;

    // 사용자 정의 구조체 또는 열거형 이름이며, 검사기가 해석한다. `한정자::이름`은 이 파일이 직접
    // 가져온 모듈의 공개 타입이다. 편집기 탐색은 마지막 이름 토큰의 범위를 따로 수집한다.
    std::string expect_type_path(std::string_view context);

    TypeExpr parse_named_type(bool in_cast, std::string_view context = "a type name");

    std::string expect_kcd_edition();

    // 검사기가 구문 분석 후 범위를 검증한다.
    std::string expect_array_length(std::string_view what);

    // `[ ... ]`를 구문 분석하고 공백을 뺀 단위 텍스트를 반환한다.  공백으로만
    // 구분된 인접 기호는 공백 하나를 유지하므로, 예를 들어
    // `[m L]`이 `mL`로 조용히 읽히는 일은 없다.
    // 단위 안에서 읽은 여러 토큰을 한 서식 조각으로 묶어 단위 기호와 연산자 사이의 원래 표기를 보존한다.
    std::string parse_unit();

    // ----- 식 -----------------------------------------------------

    bool is_assignment_op() const;

    bool is_shift_assign_op() const;

    // 보호된 진입점을 거쳐 재귀하므로 대입 연쇄도 제한된다.
    Expr parse_expression();

    Expr parse_pipe();

    // The receiver remains first. Reuse the normal call AST so argument evaluation,
    // effects, name resolution and ownership checks follow ordinary calls.
    void insert_pipe_argument(Expr& target, Expr input);

    bool is_range_op() const;

    // 범위는 '||'보다 느슨하고 파이프보다 강하게 결합한다.  비결합적이며
    // 두 경계가 모두 필요하다. 경계를 생략한 형태는 잘못 구문 분석하지 않고
    // 여기서(상한) 그리고 parse_primary에서(하한) 거부한다.
    Expr parse_range();

    Expr parse_disjunction();

    // '&&'는 비교식보다 낮은 우선순위로 왼쪽 결합 트리를 만든다.
    Expr parse_conjunction();

    // 자식이 없는 노드(높이 1)를 만든다.
    static Expr make_node(Expr::Kind kind, Position pos, std::string text);

    bool is_comparison_op() const;

    // 비교는 병합보다 느슨하게 결합하며 비결합적이다.
    Expr parse_comparison();

    Expr parse_coalesce();

    bool is_shift_op(std::string_view ch) const;

    Expr parse_bitor();

    Expr parse_bitxor();

    Expr parse_bitand();

    Expr parse_shift();

    // `{ statements }`를 중괄호 위치에 놓인 Block 식으로 구문 분석한다.
    Expr parse_block_expr(std::string_view what);

    // 조건 패턴은 성공 블록에 바인딩을 준다. if-let만
    // 대체 갈래가 필요하다. 실패한 while-let은 루프를 벗어난다.
    Expr parse_conditional();

    // `for pattern in iterable { ... }`를 구문 분석한다.  패턴은
    // let / while-let 규칙(단순 바인더, '_', 대안, 가드 없음)을 따른다.
    // iterable은 조건 머리이므로 그 '{'가 본문을 연다. 반복 계약은 검사기의 소관이다.
    Expr parse_for();

    // `loop block`을 구문 분석한다. 조건이 없으므로 본문의 '{'를 바로 연다.
    Expr parse_loop();

    // 'break'(선택적인 값 하나) 또는 'continue'를 구문 분석한다. 값을 받는 반복문이 `loop`인지와
    // 루프 안에 있는지는 검사기의 소관이다.
    Expr parse_jump();

    Expr parse_return();

    // 'break' 뒤에 값이 오는지 알려 준다.  범위 연산자도 포함되므로,
    // `break ..5`는 break를 하한으로 하는 범위로 읽히지 않고 값으로 읽힌다.
    bool begins_break_value() const;

    // cur_가 피연산자를 시작할 수 있는지 알려 준다(parse_unary와
    // parse_primary 참고).  '-'나 '['도 포함되므로 `break -1`과 `break [x]`는
    // break에 대한 산술이나 인덱싱으로 읽히지 않는다.  구분자, 다른
    // 연산자, '.'와 'as'는 포함되지 않으며, 조건 안의 '{'도 조건 뒤에 오는
    // 블록을 열므로 포함되지 않는다.
    bool begins_operand() const;

    // `pattern { '|' pattern }`를 구문 분석한다.
    std::vector<Pattern> parse_alternatives();

    void reject_pattern_guard(std::string_view construct);

    // 부호를 리터럴과 함께 넘겨 i32 범위를 검사하므로 최솟값 음수도 표현된다.
    std::int32_t pattern_integer();

    Pattern parse_pattern(int depth = 0);

    static std::uint32_t decode_single_utf8_scalar(std::string_view utf8);

    // `Type::Variant`, `Type::Variant(a, _)` 또는
    // `Type::Variant { field, field: name, field: _, .. }`를 구문 분석한다.  패턴은
    // 타입 이름 위치에 놓이고 변형 이름을 따로 기록하며,
    // 둘의 해석은 검사기에 맡긴다.
    Pattern parse_variant_pattern(int depth);

    Pattern payload_pattern(int depth);

    Expr parse_match();

    // 자식이 완성된 노드의 높이를 기록하고, kMaxTreeHeight를 넘으면
    // 거부한다.  자식은 만들어질 때 봉인되었으므로 이는
    // O(자식 수)이고 트리 전체 비용은 O(노드 수)다.
    static void seal(Expr& expr);

    static Expr make_binary(std::string op, Position pos, Expr left, Expr right);

    Expr parse_additive();

    Expr parse_multiplicative();

    Expr parse_cast();

    Expr parse_unary();

    Expr parse_question(Expr result);

    Expr parse_postfix(bool* ends_in_call = nullptr);

    Expr parse_postfix_tail(Expr receiver, bool* ends_in_call = nullptr, bool parenthesized = false);

    Expr parse_member(Expr receiver, bool allow_tuple_index = true);
    bool argument_label() const;

    // 소스 순서대로 식을 보관한다. 메서드 수신자는 첫 위치 인자다.
    void parse_arguments(Expr& call);

    bool async_closure_start() const;

    bool async_move_start() const;

    Expr parse_async_move();

    Expr parse_closure(bool moving, bool asynchronous = false);

    Expr parse_primary(bool pipe_target = false);

    // 배열 리터럴 `[]`, `[a, b,]` 또는 반복 `[value; N]`을 구문 분석한다.  현재
    // 토큰은 여는 '['이며 노드는 그 위치에 놓인다.
    Expr parse_array();

    // 이름 또는 `io::println`이나
    // `Point3::<Lps>::new` 같은 호출 경로를 공백 없이 정규화해 구문 분석한다.  한정 경로는
    // 전체 텍스트를 유지하며 Call(`Shape::Circle(r)`), 단위 변형이면 Name
    // (`Shape::Empty`), 레코드 변형이면 Construct
    // (`Shape::Box { w, h }`)가 된다. 탐색은 노드를 마지막 세그먼트에 대응시킨다.
    Expr parse_path(bool pipe_target);

    static bool inline_task_binder(const Expr& expr);

    void append_task_body(Expr& node, Expr binder);

    // 시간 제한 범위에는 클로저 앞에 일반 마감 시한 식이 있다.
    Expr parse_task_scope(Position pos, const std::string& path, bool pipe_target);

    // 이름 있는 필드나 기반 식을 가진 리터럴과 조건의 블록을 구별한다.
    // 문서의 `{ ... }` 표지에서 세 번째 점은 갱신의 기반 식이 될 수 없다.
    bool brace_opens_named_initializer() const;

    // `Name { field: expr, shorthand, ..base }`를 구문 분석한다. 현재 토큰은
    // 여는 중괄호이고, `pos`는 구조체 이름의 위치다.
    Expr parse_construct(Position pos, std::string name);

    // f"..." 리터럴을 구문 분석한다.  현재 토큰은 FormatStart이고
    // 렉서는 여는 따옴표 바로 뒤에 있으며, 그 너머는 아직 어휘 분석하지 않았다.
    Expr parse_format();

    // 검사 모드는 복구나 그룹 추적 없이 서식 리터럴을 엄격하게 읽는다.
    // 실패하면 렉서가 리터럴 안에 남으므로 그 뒤의 어떤 것도 검사할 수 없다.
    Expr checked_format_literal();

    // 닫는 따옴표에서 cur_를 갱신하지 않은 채(FormatStart 또는 마지막 구멍의 '}') 둔다.
    Expr format_literal();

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

} // namespace salus::parse_detail
