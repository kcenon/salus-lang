#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace salus::formatting {

// Raw byte spans in source order. The parser supplies roles only where the
// spelling alone is ambiguous, e.g. a comparison and a generic angle bracket.
enum class Role { Ordinary, String, Unit, LineComment, BlockComment, BlockOpen, BlockClose,
                  GenericOpen, GenericClose, Prefix, GroupOpen, IndexOpen, BinderClose, PatternOr, PatternRange };
enum class Before { Inline, Line, Section };
struct Piece {
    std::size_t begin, end;
    Role role = Role::Ordinary;
    Before before = Before::Inline;
};
using Pieces = std::vector<Piece>;

Pieces parse_pieces(std::string_view source);
std::string format(std::string_view source, std::string_view indent);

} // namespace salus::formatting
