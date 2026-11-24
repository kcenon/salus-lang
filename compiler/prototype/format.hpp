#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace salus::formatting {

// 소스 순서의 원시 바이트 구간이다. 파서는 철자만으로는 모호한 경우에만
// 역할을 제공한다. 예를 들어 비교 연산자와 제네릭 꺾쇠괄호가 그렇다.
enum class Role { Ordinary, String, Unit, LineComment, BlockComment, BlockOpen, BlockClose,
                  GenericOpen, GenericClose, Prefix, GroupOpen, IndexOpen, BinderClose, PatternOr, Range };
enum class Before { Inline, Line, Section };
// 토큰의 원문 범위와 배치 역할을 함께 보관한다. 문자열·주석 내부 바이트는 유지하면서 토큰 사이의 공백과 줄만 조절한다.
struct Piece {
    std::size_t begin, end;
    Role role = Role::Ordinary;
    Before before = Before::Inline;
};
using Pieces = std::vector<Piece>;

Pieces parse_pieces(std::string_view source);
std::string format(std::string_view source, std::string_view indent);

} // namespace salus::formatting
