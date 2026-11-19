#pragma once

#include "syntax.hpp"

#include <map>

namespace salus::navigation {

struct Span { Position start, end; }; // One-based Unicode scalar columns; end is exclusive.

// Captured only for editor inspection. Runtime ASTs don't carry token ranges.
struct Syntax {
    std::map<Position, Span> declarations;
    std::map<Position, Position> names;
    std::vector<FieldName> type_names;
    std::map<Position, std::string> incomplete_tests; // Test names remain discoverable while editing a broken body.
};

Program parse_document(std::string_view source, Syntax& locations);
void inspect(std::string_view source, std::ostream& output);

} // namespace salus::navigation
