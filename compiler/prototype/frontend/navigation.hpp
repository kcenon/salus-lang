#pragma once

#include "syntax.hpp"

#include <filesystem>
#include <map>
#include <optional>

namespace salus::navigation {

struct Span { Position start, end; }; // 1부터 시작하는 유니코드 스칼라 열 번호이며 end는 포함하지 않는다.
struct TestHeader {
    std::string name;
    std::set<std::string> verifies;
    std::optional<std::string> test_id{};
};

// 편집기 검사용으로만 수집한다. 런타임 AST는 토큰 범위를 갖지 않는다.
// 선언과 사용 위치를 파싱할 때 함께 모은다. 편집기에서 같은 이름의 지역 변수를 구분할 때는 스코프와 실제 소스 범위를 모두 사용한다.
struct Syntax {
    std::optional<Position> missing_module;
    std::map<Position, Span> declarations;
    std::map<Position, Position> names;
    std::vector<FieldName> type_names; // 한정한 타입은 전체 이름과 마지막 이름 토큰의 위치를 보관한다.
    std::map<Position, Position> local_type_ends;
    std::map<Position, TestHeader> incomplete_tests; // 깨진 본문을 편집하는 동안 파싱된 테스트 헤더를 유지한다.
};

Program parse_document(std::string_view source, Syntax& locations);
void inspect(std::string_view source, std::ostream& output,
             const std::optional<std::filesystem::path>& module_root = std::nullopt);

} // namespace salus::navigation
