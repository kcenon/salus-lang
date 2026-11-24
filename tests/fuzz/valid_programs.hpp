#pragma once

#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace salus::test {

struct ValidProgram {
    std::string id;
    std::string module;
    std::string source;
};

// 자식 깊이를 항상 줄인다. 최상위 깊이 3과 절댓값 7 이하의
// i32 잎을 쓰므로 곱셈만 중첩돼도 i32 범위 안이다.
inline std::string integer_expression(std::minstd_rand& choices, unsigned depth) {
    constexpr std::string_view atoms[] = {"n", "one", "two"};
    constexpr std::string_view operators[] = {" + ", " - ", " * "};
    if (depth == 0) return std::string(atoms[choices() % 3]);

    const auto kind = choices() % 5;
    const auto left = integer_expression(choices, depth - 1);
    if (kind == 3) return "(-" + left + ")";

    const auto right = integer_expression(choices, depth - 1);
    if (kind == 4) {
        const auto yes = integer_expression(choices, depth - 1);
        const auto no = integer_expression(choices, depth - 1);
        return "(if " + left + " < " + right + " { " + yes + " } else { " + no + " })";
    }
    return "(" + left + std::string(operators[kind]) + right + ")";
}

// 이 유한 조합은 정상 구문 회귀에만 쓴다. 프로그램 구조·배치·값의 순서가 고정돼 있다.
inline std::vector<ValidProgram> valid_programs() {
    struct Production {
        std::string_view name, declaration, body;
    };
    constexpr Production productions[] = {
        {"arithmetic", "", "((n + 2) * 3) - 1"},
        {"binding", "", "let value = { let copy = n; copy + 1 }; value"},
        {"conditional", "", "if n > 0 { n } else { 0 }"},
        {"array", "", "let values = [n, n + 1]; values[0]"},
        {"record", "struct Reading { value: i32; }", "let item = Reading { value: n }; item.value"},
        {"pattern", "enum Flag { Idle, Active }",
         "let flag = Flag::Active; match flag { Flag::Idle => 0, Flag::Active => n }"},
        {"range_loop", "", "var total: i32 = 0; for i in 0..n { total += i; } total"},
        {"interpolation", "", "text::byte_len(f\"reading {n}\")"},
    };
    struct Layout {
        std::string_view name, header, separator, indent;
    };
    constexpr Layout layouts[] = {
        {"compact", "", "", ""},
        {"lf", "// 정상 프로그램\n", "\n", "    "},
        {"bom_crlf", "\xEF\xBB\xBF" "/* 정상 프로그램 */\r\n", "\r\n", "\t"},
    };

    std::vector<ValidProgram> result;
    for (const auto& syntax : productions) {
        for (const auto& layout : layouts) {
            for (const std::string_view number : {"2", "7"}) {
                ValidProgram example;
                example.id = std::string(syntax.name) + '/' + std::string(layout.name) + '/' + std::string(number);
                example.module = "p0_valid.";
                example.module += syntax.name;
                example.source = layout.header;
                example.source += "module " + example.module + ';';
                example.source += layout.separator;
                if (!syntax.declaration.empty()) {
                    example.source += syntax.declaration;
                    example.source += layout.separator;
                }
                example.source += "fn main() -> i32 {";
                example.source += layout.separator;
                example.source += layout.indent;
                example.source += "let n: i32 = ";
                example.source += number;
                example.source += ';';
                example.source += layout.separator;
                example.source += layout.indent;
                example.source += syntax.body;
                example.source += layout.separator;
                example.source += '}';
                example.source += layout.separator;
                result.push_back(std::move(example));
            }
        }
    }
    // 표준화된 엔진과 고정 시드만 쓴다. 진단·시간·관측 결과는 생성에 입력하지 않는다.
    std::minstd_rand choices(20261124);
    for (int index = 1; index <= 24; ++index) {
        auto expression = integer_expression(choices, 3);
        result.push_back({"composition/" + std::to_string(index), "p0_valid.composition",
                          "module p0_valid.composition;\n"
                          "fn main() -> i32 {\n"
                          "    let n: i32 = 7;\n    let one: i32 = 1;\n    let two: i32 = 2;\n    " +
                              expression + "\n}\n"});
    }
    return result;
}

} // namespace salus::test
