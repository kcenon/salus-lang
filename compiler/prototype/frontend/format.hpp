#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace salus::formatting {

// 소스 순서의 원시 바이트 구간이다. 파서는 철자만으로는 모호한 경우에만
// 역할을 제공한다. 예를 들어 비교 연산자와 제네릭 꺾쇠괄호가 그렇다.
enum class Role { Ordinary, String, Unit, LineComment, BlockComment, BlockOpen, BlockClose,
                  GenericOpen, GenericClose, Prefix, GroupOpen, IndexOpen, BinderClose, PatternOr, Range,
                  OptionalTypeSuffix, MacroBang, ShiftFirst, BinaryBit, Contract, Whitespace, ByteOrderMark };
enum class Before { Inline, Line, Section };
// 토큰의 원문 범위와 배치 역할을 함께 보관한다. 문자열·주석 내부 바이트는 유지하면서 토큰 사이의 공백과 줄만 조절한다.
struct Piece {
    std::size_t begin, end;
    Role role = Role::Ordinary;
    Before before = Before::Inline;
};
using Pieces = std::vector<Piece>;

// 노드는 원문 바이트의 반열린 범위와 부모의 인덱스를 가지며 소스 순서로 열린다.
enum class SyntaxKind { File, Module, Import, Declaration, Block, Braces, Parentheses,
                        Grouping, Brackets, Index, Attribute, Generic };
struct SyntaxNode {
    SyntaxKind kind;
    std::size_t begin, end;
    std::optional<std::size_t> parent;
};

// 완전한 파일의 원문을 소유한다. leaves는 BOM부터 끝 공백까지 바이트를 빠짐없이
// 한 번씩 포함한다. 문자열(보간 포함)과 단위의 내부 철자는 한 조각으로 보존한다.
struct ConcreteSyntax {
    std::string source;
    Pieces leaves;
    std::vector<SyntaxNode> nodes;
};

Pieces parse_pieces(std::string_view source);
std::string mask_non_code(std::string_view source);
ConcreteSyntax parse_concrete(std::string_view source);
std::string format(std::string_view source, std::string_view indent);

} // namespace salus::formatting
