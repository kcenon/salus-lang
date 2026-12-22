#pragma once

#include "mir.hpp"

#include <map>

namespace salus::mir {

// 별도로 검사된 순수 스칼라 함수이다. 각 입력은 일시 정지된 프레임의 슬롯을 가리킨다.
struct DebugPredicate {
    Module code;
    std::vector<Index> inputs;
};

struct BreakpointMatches {
    std::vector<int> hits;
    std::vector<int> errors; // 실행 시간 조건 오류를 규칙마다 한 번 보고한다.
};

// 줄에 도달할 때 조건을 해당 프레임의 바인딩으로 평가한다. 적중 횟수와 조건식의 평가는 중단점 ID별로 관리한다.
// 실행 가능한 줄과 규칙은 (파일 번호, 줄)로 찾는다. 파일 번호는 Position::file이며 0이 시작 소스다. 연결한 두
// 모듈의 같은 줄 번호는 서로 다른 자리이고, 조건은 그 파일의 그 줄에서 보이는 바인딩으로만 검사한다.
class BreakpointRules {
public:
    explicit BreakpointRules(const Module& module);
    std::vector<int> lines(std::uint32_t file = 0) const;
    // 실패하면 안정적인 사유 코드를 반환하고 이전 규칙을 유지한다.
    std::string_view set(int id, std::uint32_t file, int line, std::string_view condition, std::string_view hit);
    void erase(int id);
    BreakpointMatches match(const DebugSite& at, const DebugEvaluate& evaluate);

private:
    enum class Hit { Exactly, From, Multiple };
    struct Rule {
        std::string condition, hit;
        Hit mode = Hit::From;
        unsigned threshold = 1;
        std::uint64_t count = 0;
        bool warned = false;
        std::map<const Instruction*, DebugPredicate> predicates;
    };
    using Line = std::pair<std::uint32_t, int>; // (파일 번호, 줄)
    std::map<Line, std::vector<std::pair<const Function*, const Instruction*>>> sites_;
    std::map<Line, std::map<int, Rule>> by_line_;
};

} // namespace salus::mir
